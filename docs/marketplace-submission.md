### Repository URL

https://github.com/copy0401/omarchy-font-mix

### Category

Appearance

### Tags

system

### Suggest a missing tag

_No response_

### Maintainer notes

Font Mix is a native Qt Quick desktop app (C++ + QML + a Python/fontTools
mixing engine) that mixes a wide CJK font with a narrow Latin monospaced font
into one true 2:1 `spacing=100` fontconfig family. This repository is both the
app source and the marketplace entry: `Plugin.qml` is a small `menu` plugin
that launches the installed `fontmix` binary. Installation, removal,
dependencies, and licensing (MIT) are described in the README. Runtime
dependencies: `qt6-base`, `qt6-declarative`, `qt6-svg`, `qt6-wayland`,
`python-fonttools`, `fontconfig` (all Arch/Omarchy base packages). The plugin
does not modify configuration; the app only writes its own output under the
user's fonts directory and a fontconfig scan rule to the user's `conf.d` when
the user presses Mix. No `sudo`, no privileged process control, no
download-and-execute.

### Submission checklist

- [x] The repository is public and contains installation and removal instructions.
- [x] I have documented the plugin license and any external dependencies.
- [x] I confirm that I own or have permission to submit this plugin and its preview assets.
- [x] The plugin does not overwrite user configuration without explicit consent.
- [x] I understand that approval is for listing and is not a security review.
