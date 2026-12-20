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
import hashlib
import json
import os
import re
import subprocess
import sys

STAGES = ("drawing", "writing", "installing", "verifying")


def progress(percent, stage):
    print("PROGRESS %d %s" % (max(0, min(100, int(percent))), stage), file=sys.stderr, flush=True)


def fail(message):
    print("ERROR: " + str(message), file=sys.stderr, flush=True)
    return 1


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


def write_atomic(path, data):
    directory = os.path.dirname(path) or "."
    os.makedirs(directory, exist_ok=True)
    temporary = os.path.join(directory, ".%s.tmp-%d" % (os.path.basename(path), os.getpid()))
    with open(temporary, "wb") as handle:
        handle.write(data)
    os.replace(temporary, path)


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
        raise RuntimeError("Font Mix needs python-fonttools (Arch: sudo pacman -S python-fonttools)")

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

    # Refuse to shadow a family the user already has outside Font Mix's own
    # directory; a regenerated Font Mix family is fine to replace.
    try:
        listed = subprocess.run(["fc-list", "--format", "%{family}\t%{file}\n"],
                                capture_output=True, text=True, timeout=60)
    except FileNotFoundError:
        raise RuntimeError("fontconfig's fc-list is required")
    if listed.returncode == 0:
        own = os.path.realpath(fonts_dir) + os.sep
        for line in listed.stdout.splitlines():
            fields = line.split("\t")
            if len(fields) < 2:
                continue
            names = [n.strip() for n in fields[0].split(",")]
            if family in names and not os.path.realpath(fields[1]).startswith(own):
                raise RuntimeError('the family name "%s" is already used by %s; choose another name'
                                   % (family, fields[1]))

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

    os.makedirs(fonts_dir, exist_ok=True)
    out_path = os.path.join(fonts_dir, ps_name + ".otf")
    temporary = os.path.join(fonts_dir, ".%s.tmp-%d" % (ps_name, os.getpid()))
    try:
        fb.save(temporary)
        os.replace(temporary, out_path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    progress(80, "installing")

    # The font itself is a true 2:1 dual-width font, so fontconfig's own
    # advance analysis calls it DUAL (90). A scan rule reports it as
    # monospaced (100) instead, so launchers and `fc-list :spacing=mono` find it.
    config_path = os.path.join(config_dir, "99-fontmix-%s.conf" % ps_name.lower())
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
    write_atomic(config_path, config.encode("utf-8"))
    progress(85, "installing")

    try:
        cached = subprocess.run(["fc-cache", "-f"], capture_output=True, text=True, timeout=240)
    except FileNotFoundError:
        raise RuntimeError("fontconfig's fc-cache is required")
    if cached.returncode != 0:
        raise RuntimeError("fc-cache failed: %s" % (cached.stderr.strip() or "exit status %d" % cached.returncode))
    progress(96, "verifying")

    try:
        listing = subprocess.run(["fc-list", "--format", "%{file}\t%{spacing}\n"],
                                 capture_output=True, text=True, timeout=60)
    except FileNotFoundError:
        raise RuntimeError("fontconfig's fc-list is required")
    if listing.returncode != 0:
        raise RuntimeError("fc-list failed: %s" % listing.stderr.strip())
    target = os.path.realpath(out_path)
    spacing = None
    for line in listing.stdout.splitlines():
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
