# Font Mix

![Font Mix — mix a wide CJK font with a narrow monospaced font into a true 2:1 family](preview.png)

Font Mix combines two fonts — a wide CJK font and a narrow Latin font — into
one new monospaced family laid out on a true **2:1 grid**, in the spirit of
Sarasa Gothic. A full-width CJK glyph is two cells wide; everything from the
narrow font is scaled into one cell, exactly half as wide. The mixed family is
installed for the user and registered with fontconfig as `spacing=100`.

Pick a wide font (CJK faces are tagged) and a narrow font (monospaced faces are
tagged), name the output family, press **Mix**, and preview the result in the
window straight away. Both lists are searchable by family or style.

Application id: `copy0401.font-mix` · Plugin manifest: [`manifest.json`](manifest.json).
Marketplace and submission documents: [`docs/publish.md`](docs/publish.md),
[`docs/marketplace-submission.md`](docs/marketplace-submission.md),
[`docs/app-id.md`](docs/app-id.md).

## Install

Font Mix is a native Qt Quick desktop app. This repository is both the app
source and its plugin-marketplace entry: a small `menu` plugin
([`Plugin.qml`](Plugin.qml)) launches the installed `fontmix` binary. Until a
`fontmix` package lands in `omacom/omarchy-pkgs`, build and install the app
from source:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix ~/.local
omarchy plugin add https://github.com/copy0401/omarchy-font-mix.git --enable --yes
```

The plugin is a `menu` entry in the Omarchy shell (`copy0401.font-mix`) that
launches the installed `fontmix` binary. Start the app from the launcher as
**Font Mix**, from that menu, or with the `fontmix` command.

## Uninstall

```sh
omarchy plugin remove copy0401.font-mix --yes
xargs rm < build/install_manifest.txt
```

If the app was installed from a package instead, remove it with your package
manager. Removing the app does not delete mixed fonts you created: those live
in `~/.local/share/fonts/fontmix/`, with scan rules in
`~/.config/fontconfig/conf.d/99-fontmix-*.conf`; delete them by hand and run
`fc-cache -f` if you want them gone.

## External dependencies

- Build: CMake, Make, a C++17 compiler (`base-devel` and `cmake` on Arch)
- Runtime: `qt6-base`, `qt6-declarative`, `qt6-svg`, `qt6-wayland` — the Qt Quick window and icon engine
- `python-fonttools` — the mixing engine (`src/mixer.py`, run with `/usr/bin/python3`)
- `fontconfig` — font listing, the font cache, and the `spacing=100` scan rules

## Shortcuts

| Key | Action |
| --- | --- |
| `Space` | Mix the selected fonts (`Mix` button) |
| `?` / `F1` | Show or hide the shortcut sheet |
| `Q` | Quit the app |

Bare-key shortcuts are disabled while a search field or the family name field
has focus, so `?`, `Q`, and `Space` type normally there. `F1` and `Ctrl+Q`
still work.

## How the font is built

- The wide font sets the em size, baseline, line metrics, and the full-width
  cell (for example 1000 units for Noto Sans CJK, 2048 for Microsoft YaHei).
  The narrow cell is half that.
- Every glyph mapped by the narrow font wins over the wide font's glyph for
  the same code point. The narrow font's outlines are scaled horizontally into
  the half-width cell; its advance becomes exactly 500 when the wide cell is
  1000. Codepoints only in the wide font keep half-cell or full-cell widths
  based on their original advance; zero-width combining marks stay zero-width.
- The result is a CFF OpenType font with `post.isFixedPitch = 1` and OS/2
  PANOSE proportion "monospaced" (9). It is written atomically to
  `~/.local/share/fonts/fontmix/<PostScriptName>.otf`.
- Fontconfig's scanner classifies any genuinely two-width 2:1 font as "dual"
  (spacing 90), not "mono" (100). So that launchers, terminals, and
  `fc-list :spacing=100` see the family as monospaced, Font Mix also writes a
  fontconfig scan rule to
  `~/.config/fontconfig/conf.d/99-fontmix-<postscript-name>.conf`:

  ```xml
  <match target="scan">
    <test name="family"><string>Noto Sans CJK TC + JetBrainsMono Nerd Font Mix</string></test>
    <edit name="spacing" mode="assign"><int>100</int></edit>
  </match>
  ```

  After `fc-cache -f`, `fc-list` reports the installed family at spacing 100,
  and the app verifies that before declaring success. Running `fc-query`
  directly on the font file still reports 90, because the file itself is a
  dual-width font; the installed fontconfig configuration is what reports 100.

The font and scan rule are published together as one transaction: both
destination directories are locked, an atomically published journal records
the update before any backup is created, and then the previous pair is backed
up under the names that journal records. A failure while replacing either
file rolls both back; a failure during `fc-cache` or spacing verification
also rolls the new pair back. Verification success is persisted in the
journal before the backups are removed. If the process is interrupted, the
next run finishes or rolls back the recorded update after verifying the
backups and current files, completes verification while those backups are
still available, and leaves externally modified files and backups intact.

To use the mixed family in a terminal or editor, select its family name, e.g.
`Noto Sans CJK TC + JetBrainsMono Nerd Font Mix`. The family name is
auto-suggested from the picks until you edit it; re-mixing the same name
replaces the earlier output inside Font Mix's own font directory. Font Mix
refuses to overwrite a family that already exists elsewhere, so it cannot
shadow an installed font. Family names may be up to 120 characters and cannot
contain commas, control characters, or characters XML cannot represent.

## Command line

The same engine is available without a window for scripts and agents:

```sh
fontmix list [--json]

fontmix mix --wide "<family>" --narrow "<family>" \
            [--wide-style "<style>"] [--narrow-style "<style>"] \
            [--name "<family name>"] [--out "<fonts dir>"] [--json]

fontmix help
```

- `list` prints each scalable face (`TrueType`, `CFF`, `CFF2`; bitmap PCF
  fonts are skipped) as `family`, `style`, flags (`cjk`, `mono`), and
  `file#index`. With `--json`, it prints a JSON array.
- `mix` installs the mixed family (the same files the window writes), prints a
  one-line summary or the mixer's JSON result, and exits 0 or 1 with errors on
  stderr. `--out` must point at a directory fontconfig scans (the default is
  `~/.local/share/fonts/fontmix`); the scan rule is still written to the
  user's fontconfig `conf.d`.
- Progress from the mixer is emitted as `PROGRESS <percent> <stage>` on stderr
  in the window, nothing extra on stdout in JSON mode.

## Building and testing

Dependencies: Qt 6 (`Core`, `Gui`, `Network`, `Qml`, `Quick`,
`QuickControls2`, `DBus`, and the SVG icon engine from `qt6-svg`), fontconfig,
and `python-fonttools` on the system `/usr/bin/python3` (the mixer imports
`fontTools`; the system interpreter is preferred over any mise or pyenv shim).
Tests additionally use `Qt6::Test` and the same `fontTools` to generate tiny
synthetic wide and narrow fonts.

```sh
bin/test                              # build and run the offscreen tests
cmake --install build --prefix ~/.local
```

Installing puts `fontmix` in `~/.local/bin`, adds
`copy0401.font-mix.desktop` to the app launcher as **Font Mix**, and installs
the scalable icon. The test suite covers
catalog parsing and ordering, default picks, the mix payload, a full isolated
mix with synthetic fonts (fontconfig spacing 100 and 2:1 advances verified),
bounded helper output and deadlines, transactional publication, atomic
journal writes, crash recovery with backup and destination verification,
verification persisted before commit, concurrent mixes, post-publication
rollback, family-name validation, error reporting, theme and language
following, catalog consistency, and the real window driven by keyboard and
text input.

## Limits

- The mixer rebuilds outlines, character map, and horizontal metrics, but does
  not copy OpenType shaping tables (`GSUB`/`GPOS`) or vertical metrics from
  either source. Ligatures and kerning from the sources are not carried over;
  the 2:1 cell grid, glyph outlines, and Unicode coverage are.
- Output is a single Regular-style face; choosing another source style copies
  those outlines into the mixed family's Regular face.
- When both fonts map a character, the narrow font's glyph is the one used.
- Bitmap-only fonts (PCF) and color/bitmap-only fonts are not offered.

## Languages

The interface follows Omarchy's Setup > Region > Language live, including
right-to-left layout. Catalogs live in `src/i18n/`: English (`en`), Traditional
Chinese (`zh-TW`), Simplified Chinese (`zh-CN`), Japanese (`ja`), Korean
(`ko`), and Danish (`da`). Add a new
language by copying `src/i18n/en.json`, translating its values, and adding it
to `src/resources.qrc`; `en.json` is checked to list exactly the strings the
sources translate. The desktop file carries the same languages in
`Name[<code>]`/`Comment[<code>]`.
