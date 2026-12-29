import QtQuick
import Quickshell
import Quickshell.Io

// Launch entry point for the plugin marketplace: a tiny menu that starts the
// native Font Mix desktop app. Font Mix's window is a Qt Quick
// ApplicationWindow, which the marketplace kinds (bar/bar-widget/menu/
// overlay/panel/service) cannot host directly, so the plugin wraps the
// installed `fontmix` binary the same way other native-desktop-app plugins do
// (e.g. Solitaire's "menu" plugin). It never reinstalls or reconfigures
// anything itself.
Item {
    id: root

    property string omarchyPath: ""
    property var shell
    property var manifest
    property var pluginRegistry

    // The shell summons this entry point to open the launcher menu.
    function open(payloadJson) {
        launcher.startDetached()
    }

    function close() {}

    // Runs the installed binary and tells the user when it is missing or
    // failed during startup, so a missing fontmix is reported, never silently
    // ignored.
    Process {
        id: launcher
        command: [
            "sh", "-lc",
            "binary=$(command -v fontmix 2>/dev/null) || { notify-send --urgency=critical 'Font Mix is not installed' 'Install the fontmix package and try again.' 2>/dev/null || true; printf '%s\\n' 'Font Mix: fontmix binary not found on PATH' >&2; exit 127; }; started=$(date +%s); \"$binary\"; status=$?; elapsed=$(($(date +%s)-started)); if [ $status -ne 0 ] && [ $elapsed -le 10 ]; then message=\"Font Mix failed during startup (exit $status). Run fontmix in a terminal for details.\"; notify-send --urgency=critical 'Font Mix could not start' \"$message\" 2>/dev/null || true; printf '%s\\n' \"$message\" >&2; fi; exit $status"
        ]
    }
}
