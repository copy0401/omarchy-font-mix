#!/usr/bin/env python3
"""Font Mix: combine a wide (CJK) font with a narrow (Latin) font into one
2:1 monospaced family, install it for the user, and make fontconfig report the
result as spacing 100.

Run as ``python3 -mixer-script- '<json>'`` (stdin) or ``python3 mixer.py '<json>'``.

Input JSON:
    {
      "wide":    {"file": "/path/font.ttc", "index": 3, "family": "…", "style": "…"},
      "narrow":  {"file": "/path/mono.otf", "index": 0, "family": "…", "style": "…"},
      "name":    "Family name"        (optional; default "<wide> + <narrow> Mix"),
      "fontsDir": "/custom/fonts/dir" (optional; default $XDG_DATA_HOME/fonts/fontmix),
      "configDir": "/custom/conf.d"   (optional; default $XDG_CONFIG_HOME/fontconfig/conf.d)
    }

Progress goes to stderr as ``PROGRESS <percent> <stage>`` lines, where stage is
one of drawing, writing, installing, verifying. The final result is one JSON
object on stdout. Errors are ``ERROR: <message>`` on stderr and exit status 1.
"""
import contextlib
import fcntl
import hashlib
import json
import os
import re
import secrets
import selectors
import stat
import subprocess
import sys
import tempfile
import time

STAGES = ("drawing", "writing", "installing", "verifying")

# Inner fontconfig helpers are bounded here as well as in the outer process:
# run_bounded reads no more than these limits and kills a helper that runs too
# long.
FC_LIST_TIMEOUT = 60
FC_LIST_OUTPUT_LIMIT = 16 * 1024 * 1024
FC_LIST_ERROR_LIMIT = 64 * 1024
FC_CACHE_TIMEOUT = 240
FC_CACHE_OUTPUT_LIMIT = 1024 * 1024
FC_CACHE_ERROR_LIMIT = 256 * 1024


def progress(percent, stage):
    print("PROGRESS %d %s" % (max(0, min(100, int(percent))), stage), file=sys.stderr, flush=True)


def fail(message):
    print("ERROR: " + str(message), file=sys.stderr, flush=True)
    return 1


def error_text(text, limit=4000):
    text = (text or "").strip()
    return text if len(text) <= limit else text[:limit] + "..."


def default_fonts_dir():
    base = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
    return os.path.join(base, "fonts", "fontmix")


def default_config_dir():
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
    return os.path.join(base, "fontconfig", "conf.d")


def open_font(info):
    from fontTools.ttLib import TTFont

    path = info.get("file") or ""
    if not os.path.isfile(path):
        raise RuntimeError("font file not found: %s" % path)
    index = int(info.get("index") or 0)
    kwargs = {}
    if index or path.lower().endswith((".ttc", ".otc")):
        kwargs["fontNumber"] = index
    try:
        return TTFont(path, **kwargs)
    except Exception as error:
        raise RuntimeError("cannot read %s: %s" % (path, error))


def subfont_names(font, fallback):
    for name_id in (16, 1):
        try:
            name = font["name"].getDebugName(name_id)
        except Exception:
            name = None
        if name and name.strip():
            return name.strip()
    return fallback


def advance_of(font, cmap, cp):
    name = cmap.get(cp)
    if name is None:
        return None
    return font["hmtx"].metrics.get(name, (None, 0))[0]


def xml_escape(text):
    return (text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;"))


def stage_file(path, mode, writer):
    """Write a sibling temporary file and return its path.

    The temporary name comes from tempfile.mkstemp, so it is unpredictable and
    created exclusively instead of being opened through a pre-made path.
    """
    directory = os.path.dirname(path) or "."
    os.makedirs(directory, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix=".%s.fontmix-" % os.path.basename(path), suffix=".tmp", dir=directory)
    try:
        with os.fdopen(fd, "wb") as handle:
            writer(handle)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, mode)
        return temporary
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def write_atomic(path, data):
    temporary = stage_file(path, 0o644, lambda handle: handle.write(data))
    try:
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            try:
                os.unlink(temporary)
            except OSError:
                pass


def run_bounded(command, timeout, output_limit, error_limit):
    """Run a helper with bounded stdout/stderr and a wall-clock deadline.

    Returns (returncode, stdout, stderr). Output beyond the limits or a helper
    that reaches the deadline is killed and reported as a RuntimeError.
    """
    try:
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    except FileNotFoundError:
        raise RuntimeError("fontconfig's %s is required" % command[0])

    selector = selectors.DefaultSelector()
    streams = {}
    timed_out = False
    try:
        for stream, name, limit in ((process.stdout, "output", output_limit),
                                    (process.stderr, "error output", error_limit)):
            fd = stream.fileno()
            os.set_blocking(fd, False)
            entry = [name, limit, bytearray()]
            streams[fd] = entry
            selector.register(fd, selectors.EVENT_READ, entry)

        deadline = time.monotonic() + timeout
        while selector.get_map():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                break
            for key, _ in selector.select(remaining):
                _, limit, data = key.data
                try:
                    chunk = os.read(key.fd, 65536)
                except BlockingIOError:
                    continue
                if not chunk:
                    selector.unregister(key.fileobj)
                    continue
                if len(data) + len(chunk) > limit:
                    raise RuntimeError("%s produced too much %s" % (command[0], key.data[0]))
                data.extend(chunk)
        if not timed_out:
            remaining = max(0.0, deadline - time.monotonic())
            try:
                process.wait(timeout=remaining)
            except subprocess.TimeoutExpired:
                timed_out = True
        if timed_out:
            raise RuntimeError("%s did not finish within %d seconds" % (command[0], timeout))
        output = b"".join(bytes(entry[2]) for entry in streams.values() if entry[0] == "output")
        errors = b"".join(bytes(entry[2]) for entry in streams.values() if entry[0] == "error output")
        return process.returncode, output.decode("utf-8", "replace"), errors.decode("utf-8", "replace")
    finally:
        selector.close()
        if process.poll() is None:
            process.kill()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        for stream in (process.stdout, process.stderr):
            try:
                stream.close()
            except OSError:
                pass


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def sync_directory(path):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        return
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


@contextlib.contextmanager
def publication_locks(fonts_dir, config_dir):
    """Serialize publication into both destination directories.

    Locking the directories themselves leaves no lock file in the user's font
    or fontconfig directories. Locks are taken in a stable order so two runs
    can never deadlock each other.
    """
    directories = []
    for directory in (fonts_dir, config_dir):
        os.makedirs(directory, exist_ok=True)
        real = os.path.realpath(directory)
        if real not in directories:
            directories.append(real)
    descriptors = []
    try:
        for directory in sorted(directories):
            try:
                fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
            except OSError as error:
                raise RuntimeError("cannot lock %s: %s" % (directory, error))
            try:
                fcntl.flock(fd, fcntl.LOCK_EX)
            except OSError as error:
                os.close(fd)
                raise RuntimeError("cannot lock %s: %s" % (directory, error))
            descriptors.append(fd)
        yield
    finally:
        for fd in reversed(descriptors):
            try:
                fcntl.flock(fd, fcntl.LOCK_UN)
            finally:
                os.close(fd)


def create_backup(path):
    """Hard-link an existing output to a fresh unpredictable sibling name."""
    directory = os.path.dirname(path)
    base = os.path.basename(path)
    for _ in range(32):
        candidate = os.path.join(directory, ".%s.%s.bak" % (base, secrets.token_hex(8)))
        try:
            os.link(path, candidate, follow_symlinks=False)
        except FileExistsError:
            continue
        except OSError as error:
            raise RuntimeError("cannot back up %s: %s" % (path, error))
        if os.path.islink(candidate) or not os.path.isfile(candidate):
            try:
                os.unlink(candidate)
            except OSError:
                pass
            raise RuntimeError("refusing to back up non-regular file %s" % path)
        return candidate
    raise RuntimeError("could not create a backup for %s" % path)


def write_journal(path, journal):
    data = json.dumps(journal, ensure_ascii=False, sort_keys=True).encode("utf-8")
    flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_NOFOLLOW | os.O_CLOEXEC
    try:
        fd = os.open(path, flags, 0o600)
    except OSError as error:
        raise RuntimeError("cannot create transaction journal %s: %s" % (path, error))
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
    except BaseException:
        try:
            os.unlink(path)
        except OSError:
            pass
        raise
    sync_directory(os.path.dirname(path))


def _valid_sha(value):
    return isinstance(value, str) and len(value) == 64 and all(c in "0123456789abcdef" for c in value)


def read_journal(path, family, out_path, config_path):
    if os.path.islink(path):
        raise RuntimeError("refusing to read symlinked transaction journal %s" % path)
    if not os.path.isfile(path):
        raise RuntimeError("transaction journal %s is not a regular file" % path)
    try:
        with open(path, "rb") as handle:
            raw = handle.read(256 * 1024 + 1)
        if len(raw) > 256 * 1024:
            raise RuntimeError("transaction journal %s is too large" % path)
        journal = json.loads(raw.decode("utf-8"))
    except RuntimeError:
        raise
    except Exception as error:
        raise RuntimeError("cannot read transaction journal %s: %s" % (path, error))

    if not isinstance(journal, dict) or journal.get("version") != 1:
        raise RuntimeError("unsupported transaction journal %s" % path)
    if journal.get("family") != family or journal.get("outPath") != out_path \
            or journal.get("configPath") != config_path:
        raise RuntimeError("transaction journal %s belongs to another family" % path)

    allowed_dirs = {os.path.dirname(out_path), os.path.dirname(config_path)}
    staged = journal.get("staged")
    if not isinstance(staged, list) or not all(
            isinstance(item, str) and os.path.dirname(item) in allowed_dirs
            and os.path.basename(item).startswith(".") and item.endswith(".tmp")
            for item in staged):
        raise RuntimeError("transaction journal %s has an invalid staging list" % path)

    targets = journal.get("targets")
    if not isinstance(targets, list) or len(targets) != 2:
        raise RuntimeError("transaction journal %s has an invalid target list" % path)
    seen = set()
    for target in targets:
        if not isinstance(target, dict):
            raise RuntimeError("transaction journal %s has an invalid target" % path)
        target_path = target.get("path")
        if target_path not in (out_path, config_path) or target_path in seen:
            raise RuntimeError("transaction journal %s names an unexpected target" % path)
        seen.add(target_path)
        if not _valid_sha(target.get("newSha256")):
            raise RuntimeError("transaction journal %s has an invalid new checksum" % path)
        backup = target.get("backup")
        old_sha = target.get("oldSha256")
        if backup is None:
            if old_sha is not None:
                raise RuntimeError("transaction journal %s has an unexpected old checksum" % path)
        else:
            if not isinstance(backup, str) or os.path.dirname(backup) != os.path.dirname(target_path) \
                    or not os.path.basename(backup).startswith(".") or not backup.endswith(".bak"):
                raise RuntimeError("transaction journal %s has an invalid backup path" % path)
            if not _valid_sha(old_sha):
                raise RuntimeError("transaction journal %s has an invalid old checksum" % path)
    return journal


def cleanup_staging(out_path, config_path):
    """Remove staging files left behind by a crashed earlier run."""
    for path in (out_path, config_path):
        directory = os.path.dirname(path)
        prefix = "." + os.path.basename(path) + ".fontmix-"
        try:
            names = os.listdir(directory)
        except OSError:
            continue
        for name in names:
            if not name.startswith(prefix) or not name.endswith(".tmp"):
                continue
            candidate = os.path.join(directory, name)
            if os.path.islink(candidate) or not os.path.isfile(candidate):
                continue
            try:
                os.unlink(candidate)
            except OSError:
                pass


def recover_transaction(journal_path, family, out_path, config_path):
    """Roll back an interrupted publication so both outputs stay in sync."""
    if not os.path.lexists(journal_path):
        return
    journal = read_journal(journal_path, family, out_path, config_path)

    def matches_current(path, digest):
        return os.path.isfile(path) and not os.path.islink(path) and sha256_file(path) == digest

    if all(matches_current(target["path"], target["newSha256"]) for target in journal["targets"]):
        # Both outputs were already published; finish cleaning up the
        # transaction instead of rolling back completed work.
        for staged in journal["staged"]:
            if os.path.lexists(staged) and os.path.isfile(staged) and not os.path.islink(staged):
                try:
                    os.unlink(staged)
                except OSError:
                    pass
        for target in journal["targets"]:
            backup = target["backup"]
            if backup and os.path.lexists(backup):
                try:
                    os.unlink(backup)
                except OSError as error:
                    raise RuntimeError("cannot remove backup %s: %s" % (backup, error))
        try:
            os.unlink(journal_path)
        except OSError as error:
            raise RuntimeError("cannot remove transaction journal %s: %s" % (journal_path, error))
        for directory in {os.path.dirname(out_path), os.path.dirname(config_path)}:
            sync_directory(directory)
        return

    problems = []
    for target in journal["targets"]:
        path = target["path"]
        backup = target["backup"]
        old_sha = target["oldSha256"]
        new_sha = target["newSha256"]
        if backup is not None:
            if os.path.lexists(backup):
                if os.path.islink(backup) or not os.path.isfile(backup):
                    problems.append("backup %s is not a regular file" % backup)
                    continue
                try:
                    os.replace(backup, path)
                except OSError as error:
                    problems.append("cannot restore %s: %s" % (path, error))
            elif os.path.isfile(path) and not os.path.islink(path) and sha256_file(path) == old_sha:
                # An earlier recovery already restored this destination.
                continue
            else:
                problems.append("backup %s is missing" % backup)
        elif os.path.lexists(path):
            if os.path.islink(path) or not os.path.isfile(path):
                problems.append("unexpected non-regular file at %s" % path)
            elif sha256_file(path) == new_sha:
                try:
                    os.unlink(path)
                except OSError as error:
                    problems.append("cannot remove partial output %s: %s" % (path, error))
            else:
                problems.append("unexpected file at %s" % path)
    if problems:
        raise RuntimeError("cannot recover the interrupted Font Mix update: %s" % "; ".join(problems))

    for staged in journal["staged"]:
        try:
            if os.path.lexists(staged):
                os.unlink(staged)
        except OSError as error:
            raise RuntimeError("cannot remove staged file %s: %s" % (staged, error))
    for target in journal["targets"]:
        backup = target["backup"]
        if backup and os.path.lexists(backup):
            try:
                os.unlink(backup)
            except OSError as error:
                raise RuntimeError("cannot remove backup %s: %s" % (backup, error))
    try:
        os.unlink(journal_path)
    except OSError as error:
        raise RuntimeError("cannot remove transaction journal %s: %s" % (journal_path, error))
    for directory in {os.path.dirname(out_path), os.path.dirname(config_path)}:
        sync_directory(directory)


def check_family_available(family, out_path, config_path):
    check_destination(out_path, family, True)
    check_destination(config_path, family, False)
    target_path = os.path.realpath(out_path)
    fonts_dir = os.path.dirname(target_path)
    staging_prefix = "." + os.path.basename(target_path) + "."
    returncode, output, _ = run_bounded(["fc-list", "--format", "%{family}\t%{file}\n"],
                                        FC_LIST_TIMEOUT, FC_LIST_OUTPUT_LIMIT, FC_LIST_ERROR_LIMIT)
    if returncode == 0:
        for line in output.splitlines():
            fields = line.split("\t")
            if len(fields) < 2:
                continue
            names = [n.strip() for n in fields[0].split(",")]
            if family in names and os.path.realpath(fields[1]) != target_path:
                listed_path = os.path.realpath(fields[1])
                # A staged sibling font may already be visible to fc-list; it
                # will either become this family's output or be removed.
                if os.path.dirname(listed_path) == fonts_dir \
                        and os.path.basename(listed_path).startswith(staging_prefix) \
                        and listed_path.endswith(".tmp"):
                    continue
                raise RuntimeError('the family name "%s" is already used by %s; choose another name'
                                   % (family, fields[1]))


def publish_transaction(journal_path, family, out_path, config_path, font_temp, config_temp):
    """Publish both staged outputs under a journal, or restore the old pair."""
    check_destination(out_path, family, True)
    check_destination(config_path, family, False)
    targets = []
    try:
        for path, temporary in ((out_path, font_temp), (config_path, config_temp)):
            existed = os.path.lexists(path)
            old_sha = sha256_file(path) if existed else None
            backup = create_backup(path) if existed else None
            targets.append({
                "path": path,
                "backup": backup,
                "oldSha256": old_sha,
                "newSha256": sha256_file(temporary),
            })
        journal = {
            "version": 1,
            "family": family,
            "outPath": out_path,
            "configPath": config_path,
            "staged": [font_temp, config_temp],
            "targets": targets,
        }
        write_journal(journal_path, journal)
    except BaseException:
        for target in targets:
            backup = target["backup"]
            if backup and os.path.lexists(backup):
                try:
                    os.unlink(backup)
                except OSError:
                    pass
        raise
    try:
        check_destination(out_path, family, True)
        check_destination(config_path, family, False)
        os.replace(font_temp, out_path)
        sync_directory(os.path.dirname(out_path))
        os.replace(config_temp, config_path)
        sync_directory(os.path.dirname(config_path))
    except BaseException as error:
        try:
            recover_transaction(journal_path, family, out_path, config_path)
        except Exception as recovery_error:
            raise RuntimeError("publication failed (%s) and recovery failed: %s" % (error, recovery_error))
        if isinstance(error, RuntimeError):
            raise
        raise RuntimeError("publication failed: %s" % error)
    for target in targets:
        backup = target["backup"]
        if backup:
            try:
                os.unlink(backup)
            except OSError:
                pass
    for directory in {os.path.dirname(out_path), os.path.dirname(config_path)}:
        sync_directory(directory)
    try:
        os.unlink(journal_path)
    except OSError as error:
        try:
            recover_transaction(journal_path, family, out_path, config_path)
        except Exception as recovery_error:
            raise RuntimeError("cannot commit publication (%s) and recovery failed: %s"
                               % (error, recovery_error))
        raise RuntimeError("cannot commit publication: %s" % error)
    sync_directory(os.path.dirname(config_path))


def is_fontmix_font(path, family):
    """True only for a regular Font Mix output file for this family."""
    from fontTools.ttLib import TTFont

    try:
        font = TTFont(path, lazy=True)
    except Exception:
        return False
    try:
        names = font["name"]
        manufacturer = (names.getDebugName(8) or "").strip()
        description = (names.getDebugName(10) or "").strip()
        actual_family = (names.getDebugName(16) or names.getDebugName(1) or "").strip()
        return (manufacturer == "Font Mix"
                and description.startswith("2:1 mixed font:")
                and actual_family == family)
    except Exception:
        return False
    finally:
        font.close()


def is_fontmix_config(path, family):
    """True only for a regular Font Mix scan rule generated for this family."""
    try:
        with open(path, "rb") as handle:
            text = handle.read(1024 * 1024).decode("utf-8")
    except (OSError, UnicodeError):
        return False
    marker = "<!-- Generated by Font Mix: %s is a 2:1 mixed font. -->" % xml_escape(family)
    return marker in text and 'target="scan"' in text and "<int>100</int>" in text


def check_destination(path, family, is_font):
    """Refuse to replace a path Font Mix did not generate for this family.

    The family-name lookup in fc-list only sees indexed display names; these
    explicit final-path checks protect existing files even when fontconfig has
    not indexed them yet, or when the path is a symlink or another file type.
    """
    if os.path.islink(path):
        raise RuntimeError("refusing to replace the symbolic link %s; choose another name" % path)
    if not os.path.lexists(path):
        return
    if not os.path.isfile(path):
        raise RuntimeError("refusing to replace the non-regular file %s; choose another name" % path)
    owned = is_fontmix_font(path, family) if is_font else is_fontmix_config(path, family)
    if not owned:
        kind = "font file" if is_font else "fontconfig file"
        raise RuntimeError('the %s %s already exists and was not generated by Font Mix for "%s"; '
                           "choose another name" % (kind, path, family))


def postscript_name(family, style="Regular"):
    ascii_part = re.sub(r"[^A-Za-z0-9]", "", family)
    if len(ascii_part) < 3 or ascii_part.isdigit():
        ascii_part = "FontMix" + hashlib.sha1(family.encode("utf-8")).hexdigest()[:6]
    return (ascii_part[:54] + "-" + style)[:63]


def mix(args):
    progress(2, "drawing")
    try:
        from fontTools.ttLib import TTFont  # noqa: F401
        from fontTools.ttLib.tables.O_S_2f_2 import Panose
        from fontTools.fontBuilder import FontBuilder
        from fontTools.pens.t2CharStringPen import T2CharStringPen
        from fontTools.pens.transformPen import TransformPen
    except ImportError:
        raise RuntimeError("Font Mix needs python-fonttools; install it with your package manager")

    wide_info = args.get("wide") or {}
    narrow_info = args.get("narrow") or {}
    if not wide_info.get("file") or not narrow_info.get("file"):
        raise RuntimeError("choose both a wide font and a narrow font")

    wide = open_font(wide_info)
    narrow = open_font(narrow_info)

    upm = wide["head"].unitsPerEm
    wide_cmap = wide.getBestCmap()
    narrow_cmap = narrow.getBestCmap()
    if not wide_cmap:
        raise RuntimeError("the wide font has no usable Unicode character map")
    if not narrow_cmap:
        raise RuntimeError("the narrow font has no usable Unicode character map")

    # The wide cell is how far a full-width ideograph advances in the wide
    # font; the narrow cell is exactly half of it, which is what makes the
    # result line up in a terminal.
    wide_cell = None
    for cp in (0x4E2D, 0x6F22, 0x3042, 0xAC00, 0x4E00):
        advance = advance_of(wide, wide_cmap, cp)
        if advance:
            wide_cell = advance
            break
    if not wide_cell:
        wide_cell = upm
    if wide_cell % 2:
        raise RuntimeError("the wide font's cell (%d) is odd, so an exact 2:1 mix is impossible" % wide_cell)
    narrow_cell = wide_cell // 2
    half = narrow_cell

    # Where each character comes from: the narrow font wins wherever it has a
    # glyph for the character, and the wide font fills in everything else.
    winners = {}
    for cp, name in wide_cmap.items():
        if name == ".notdef":
            continue
        winners[cp] = ("wide", name)
    for cp, name in narrow_cmap.items():
        if name == ".notdef":
            continue
        winners[cp] = ("narrow", name)

    used = set(winners.values())
    used.add(("wide", ".notdef"))
    used.add(("narrow", ".notdef"))
    ordered = sorted(used, key=lambda x: (0 if x == ("wide", ".notdef") else 1, x[0], x[1]))

    glyph_order = []
    out_name = {}
    for source, name in ordered:
        candidate = name if source == "wide" else "mix." + name
        while candidate in glyph_order:
            candidate += "."
        out_name[(source, name)] = candidate
        glyph_order.append(candidate)
    cmap = {cp: out_name[(source, name)] for cp, (source, name) in winners.items()}

    # Scale the narrow font so that it sits in the same em as the wide font
    # and its advance becomes the half cell.
    narrow_upm = narrow["head"].unitsPerEm
    narrow_advance = None
    for ch in ("M", "0", "n", "A", "H", "m", " "):
        advance = advance_of(narrow, narrow_cmap, ord(ch))
        if advance:
            narrow_advance = advance
            break
    if not narrow_advance:
        narrow_advance = narrow_upm // 2
    scale_x = narrow_cell / narrow_advance
    scale_y = upm / narrow_upm

    wide_gs = wide.getGlyphSet()
    narrow_gs = narrow.getGlyphSet()
    wide_hmtx = wide["hmtx"].metrics
    narrow_hmtx = narrow["hmtx"].metrics

    char_strings = {}
    metrics = {}
    total = len(out_name)
    step = max(1, total // 40)
    for done, ((source, name), gname) in enumerate(out_name.items(), 1):
        if source == "wide":
            original = wide_hmtx.get(name, (0, 0))[0]
            if original == 0:
                advance = 0
            elif original <= half + max(1, half // 10):
                advance = half
            else:
                advance = wide_cell
            pen = T2CharStringPen(advance, wide_gs)
            wide_gs[name].draw(pen)
            if done % step == 0 or done == total:
                progress(3 + 62 * done / total, "drawing")
        else:
            original = narrow_hmtx.get(name, (0, 0))[0]
            advance = 0 if original == 0 else narrow_cell
            pen = T2CharStringPen(advance, narrow_gs)
            narrow_gs[name].draw(TransformPen(pen, (scale_x, 0, 0, scale_y, 0, 0)))
        char_strings[gname] = pen.getCharString()
        metrics[gname] = (advance, 0)

    progress(68, "writing")
    wide_family = (wide_info.get("family") or subfont_names(wide, "Wide")).strip()
    narrow_family = (narrow_info.get("family") or subfont_names(narrow, "Narrow")).strip()
    family = (args.get("name") or "").strip() or ("%s + %s Mix" % (wide_family, narrow_family))
    if any(ord(c) < 0x20 for c in family):
        raise RuntimeError("the family name can't contain control characters")
    if "," in family:
        raise RuntimeError("the family name can't contain a comma")
    style = "Regular"
    full_name = family + " " + style
    version = "Version 1.000"
    ps_name = postscript_name(family, style)

    fonts_dir = args.get("fontsDir") or default_fonts_dir()
    config_dir = args.get("configDir") or default_config_dir()
    fonts_dir = os.path.abspath(os.path.expanduser(fonts_dir))
    config_dir = os.path.abspath(os.path.expanduser(config_dir))
    out_path = os.path.join(fonts_dir, ps_name + ".otf")
    config_path = os.path.join(config_dir, "99-fontmix-%s.conf" % ps_name.lower())
    journal_path = os.path.join(config_dir, ".fontmix-%s.journal" % ps_name.lower())

    # Finish any publication an earlier run could not complete, then check the
    # final files themselves and family names before drawing anything.
    with publication_locks(fonts_dir, config_dir):
        recover_transaction(journal_path, family, out_path, config_path)
    check_family_available(family, out_path, config_path)

    panose = Panose()
    panose.bFamilyType = 2
    panose.bWeight = 5
    panose.bProportion = 9  # monospaced

    wide_os2 = wide["OS/2"] if "OS/2" in wide else None
    wide_hhea = wide["hhea"]
    typo_ascender = getattr(wide_os2, "sTypoAscender", wide_hhea.ascent) if wide_os2 else wide_hhea.ascent
    typo_descender = getattr(wide_os2, "sTypoDescender", wide_hhea.descent) if wide_os2 else wide_hhea.descent
    typo_line_gap = getattr(wide_os2, "sTypoLineGap", wide_hhea.lineGap) if wide_os2 else wide_hhea.lineGap
    win_ascent = getattr(wide_os2, "usWinAscent", wide_hhea.ascent) if wide_os2 else wide_hhea.ascent
    win_descent = getattr(wide_os2, "usWinDescent", -wide_hhea.descent) if wide_os2 else -wide_hhea.descent
    x_height = (getattr(wide_os2, "sxHeight", 0) if wide_os2 else 0) or int(upm * 0.5)
    cap_height = (getattr(wide_os2, "sCapHeight", 0) if wide_os2 else 0) or int(upm * 0.7)

    fb = FontBuilder(upm, isTTF=False)
    fb.setupGlyphOrder(glyph_order)
    fb.setupCharacterMap(cmap)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=wide_hhea.ascent, descent=wide_hhea.descent, lineGap=wide_hhea.lineGap)
    fb.setupNameTable({
        "familyName": family,
        "styleName": style,
        "uniqueFontIdentifier": "%s; %s" % (version, ps_name),
        "fullName": full_name,
        "version": version,
        "psName": ps_name,
        "copyright": "Mixed with Font Mix from %s and %s" % (wide_family, narrow_family),
        "manufacturer": "Font Mix",
        "description": "2:1 mixed font: %s + %s" % (wide_family, narrow_family),
    })
    fb.setupOS2(
        sTypoAscender=typo_ascender,
        sTypoDescender=typo_descender,
        sTypoLineGap=typo_line_gap,
        usWinAscent=win_ascent,
        usWinDescent=win_descent,
        sxHeight=x_height,
        sCapHeight=cap_height,
        usWeightClass=400,
        usWidthClass=5,
        fsSelection=0x40,
        fsType=0,
        panose=panose,
        achVendID="MIX ",
        usDefaultChar=0,
        usBreakChar=32,
        usMaxContext=0,
    )
    fb.setupPost(isFixedPitch=1, keepGlyphNames=False)
    fb.font["post"].isFixedPitch = 1
    cff_info = {
        "FullName": full_name,
        "FamilyName": family,
        "Weight": style,
        "version": version,
        "Notice": "Mixed with Font Mix",
        "Copyright": "",
        "isFixedPitch": 1,
        "ItalicAngle": 0,
        "UnderlinePosition": -int(upm * 0.1),
        "UnderlineThickness": max(1, int(upm * 0.05)),
    }
    fb.setupCFF(ps_name, cff_info, char_strings, {"defaultWidthX": narrow_cell, "nominalWidthX": 0})

    # The font itself is a true 2:1 dual-width font, so fontconfig's own
    # advance analysis calls it DUAL (90). A scan rule reports it as
    # monospaced (100) instead, so launchers and `fc-list :spacing=mono` find it.
    config = (
        '<?xml version="1.0"?>\n'
        '<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">\n'
        '<fontconfig>\n'
        '  <!-- Generated by Font Mix: %s is a 2:1 mixed font. -->\n'
        '  <match target="scan">\n'
        '    <test name="family"><string>%s</string></test>\n'
        '    <edit name="spacing" mode="assign"><int>100</int></edit>\n'
        '  </match>\n'
        '</fontconfig>\n' % (xml_escape(family), xml_escape(family))
    )
    font_temp = None
    config_temp = None
    try:
        with publication_locks(fonts_dir, config_dir):
            # Recover, re-check, stage and publish while both directories are
            # locked, so a concurrent run cannot pass the same checks or
            # observe a half updated pair.
            cleanup_staging(out_path, config_path)
            recover_transaction(journal_path, family, out_path, config_path)
            check_family_available(family, out_path, config_path)
            font_temp = stage_file(out_path, 0o644, fb.save)
            config_temp = stage_file(config_path, 0o644, lambda handle: handle.write(config.encode("utf-8")))
            publish_transaction(journal_path, family, out_path, config_path, font_temp, config_temp)
            font_temp = None
            config_temp = None
    finally:
        for leftover in (font_temp, config_temp):
            if leftover and os.path.exists(leftover):
                try:
                    os.unlink(leftover)
                except OSError:
                    pass
    progress(80, "installing")
    progress(85, "installing")

    returncode, _, errors = run_bounded(["fc-cache", "-f"], FC_CACHE_TIMEOUT,
                                        FC_CACHE_OUTPUT_LIMIT, FC_CACHE_ERROR_LIMIT)
    if returncode != 0:
        raise RuntimeError("fc-cache failed: %s" % (error_text(errors) or "exit status %d" % returncode))
    progress(96, "verifying")

    returncode, output, errors = run_bounded(["fc-list", "--format", "%{file}\t%{spacing}\n"],
                                             FC_LIST_TIMEOUT, FC_LIST_OUTPUT_LIMIT, FC_LIST_ERROR_LIMIT)
    if returncode != 0:
        raise RuntimeError("fc-list failed: %s" % error_text(errors))
    target = os.path.realpath(out_path)
    spacing = None
    for line in output.splitlines():
        fields = line.split("\t")
        if len(fields) >= 2 and os.path.realpath(fields[0]) == target:
            text = fields[1].strip()
            spacing = int(text) if text else 0
    if spacing != 100:
        raise RuntimeError("fontconfig reports spacing %s for %s instead of 100" % (spacing, family))
    progress(100, "verifying")

    return {
        "ok": True,
        "family": family,
        "style": style,
        "psName": ps_name,
        "file": out_path,
        "config": config_path,
        "spacing": spacing,
        "wideCell": wide_cell,
        "narrowCell": narrow_cell,
        "glyphs": len(glyph_order),
    }


def main():
    if len(sys.argv) != 2:
        return fail("expected one JSON argument")
    try:
        args = json.loads(sys.argv[1])
    except ValueError as error:
        return fail("bad arguments: %s" % error)
    try:
        result = mix(args)
    except RuntimeError as error:
        return fail(error)
    except Exception as error:  # unexpected failure: still report it as one line
        return fail("%s: %s" % (type(error).__name__, error))
    print(json.dumps(result, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
