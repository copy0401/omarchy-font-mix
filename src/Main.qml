import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1200
    height: 820
    minimumWidth: 960
    minimumHeight: 620
    visible: true
    title: qsTr("Font Mix")
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool typing: wideSearch.activeFocus || narrowSearch.activeFocus || familyField.activeFocus

    // Text the preview shows in whatever family was just mixed. Four lines, so
    // each can be translated on its own.
    readonly property string sampleText: [
        qsTr("The quick brown fox jumps over 13 lazy dogs."),
        qsTr("0123456789 !@#$%^&*() { } [ ]"),
        qsTr("中文字體混排測試 永和九年，歲在癸丑"),
        qsTr("if (x != 0) return \"你好\";")
    ].join("\n")

    property var wideMatches: win.filterFonts(backend.wideFonts, wideSearch.text)
    property var narrowMatches: win.filterFonts(backend.narrowFonts, narrowSearch.text)

    function filterFonts(list, query) {
        const needle = query.trim().toLowerCase()
        if (needle === "")
            return list
        const found = []
        for (let i = 0; i < list.length; ++i) {
            const face = list[i]
            if (face.family.toLowerCase().indexOf(needle) >= 0
                    || face.style.toLowerCase().indexOf(needle) >= 0)
                found.push(face)
        }
        return found
    }

    function stageText(stage) {
        switch (stage) {
        case "drawing":
            return qsTr("Drawing glyphs…")
        case "writing":
            return qsTr("Writing the font file…")
        case "installing":
            return qsTr("Updating the font cache…")
        case "verifying":
            return qsTr("Checking fontconfig spacing…")
        default:
            return qsTr("Working…")
        }
    }

    // Bare-key shortcuts are off while a text field has the keyboard.
    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Space"; enabled: !win.typing && backend.canMix; onActivated: backend.mix() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }
    Shortcut { sequences: [StandardKey.Quit]; onActivated: Qt.quit() }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 14

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Mix two fonts into one 2:1 monospace family")
                    font.pixelSize: 22
                    font.bold: true
                    elide: Text.ElideRight
                }

                Rectangle {
                    radius: Math.min(4, theme.radius)
                    color: theme.accent
                    implicitWidth: spacingBadge.implicitWidth + 16
                    implicitHeight: spacingBadge.implicitHeight + 10

                    Label {
                        id: spacingBadge
                        anchors.centerIn: parent
                        text: qsTr("fontconfig spacing 100")
                        color: theme.accentForeground
                        font.pixelSize: 12
                        font.bold: true
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: backend.catalogError !== ""
                text: qsTr("Fonts could not be listed: %1").arg(backend.catalogError)
                color: theme.colors.red || theme.foreground
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 16

                // Wide (CJK) picker.
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 320
                    Layout.minimumWidth: 260
                    spacing: 6

                    Label {
                        text: qsTr("Wide font — CJK, 2 cells")
                        font.bold: true
                    }

                    TextField {
                        id: wideSearch
                        objectName: "wideSearch"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Search fonts")
                        selectByMouse: true
                        onAccepted: {
                            if (win.wideMatches.length > 0)
                                backend.selectWide(win.wideMatches[0].key)
                            focus = false
                        }
                        Keys.onPressed: function (event) {
                            if (event.key === Qt.Key_Escape) {
                                focus = false
                                event.accepted = true
                            }
                        }
                    }

                    Label {
                        objectName: "wideSelection"
                        Layout.fillWidth: true
                        text: backend.wideLabel !== "" ? qsTr("Selected: %1").arg(backend.wideLabel) : qsTr("No font selected")
                        color: theme.colors.muted || theme.foreground
                        elide: Text.ElideRight
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: theme.colors.lighter_background || theme.background
                        border.color: theme.colors.selection
                        border.width: 1
                        radius: Math.min(4, theme.radius)
                        clip: true

                        ListView {
                            id: wideList
                            objectName: "wideList"
                            anchors.fill: parent
                            anchors.margins: 4
                            clip: true
                            spacing: 2
                            model: win.wideMatches
                            ScrollBar.vertical: ScrollBar { }

                            delegate: Rectangle {
                                id: wideRow
                                required property var modelData
                                width: ListView.view.width
                                height: 38
                                radius: Math.min(4, theme.radius)
                                color: backend.wideKey === modelData.key ? theme.colors.selection : "transparent"

                                Label {
                                    anchors.left: parent.left
                                    anchors.right: wideBadges.left
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: modelData.family + "  ·  " + modelData.style
                                    elide: Text.ElideRight
                                }

                                Row {
                                    id: wideBadges
                                    anchors.right: parent.right
                                    anchors.rightMargin: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 4

                                    Rectangle {
                                        visible: wideRow.modelData.cjk
                                        radius: Math.min(4, theme.radius)
                                        color: theme.accent
                                        implicitWidth: wideCjkLabel.implicitWidth + 8
                                        implicitHeight: wideCjkLabel.implicitHeight + 4

                                        Label {
                                            id: wideCjkLabel
                                            anchors.centerIn: parent
                                            text: qsTr("CJK")
                                            color: theme.accentForeground
                                            font.pixelSize: 10
                                            font.bold: true
                                        }
                                    }
                                }

                                TapHandler {
                                    onTapped: backend.selectWide(wideRow.modelData.key)
                                }
                            }
                        }

                        Label {
                            anchors.centerIn: parent
                            visible: wideList.count === 0
                            text: qsTr("No fonts match")
                            color: theme.colors.muted || theme.foreground
                        }
                    }
                }

                // Narrow (Latin) picker.
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 320
                    Layout.minimumWidth: 260
                    spacing: 6

                    Label {
                        text: qsTr("Narrow font — Latin, 1 cell")
                        font.bold: true
                    }

                    TextField {
                        id: narrowSearch
                        objectName: "narrowSearch"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Search fonts")
                        selectByMouse: true
                        onAccepted: {
                            if (win.narrowMatches.length > 0)
                                backend.selectNarrow(win.narrowMatches[0].key)
                            focus = false
                        }
                        Keys.onPressed: function (event) {
                            if (event.key === Qt.Key_Escape) {
                                focus = false
                                event.accepted = true
                            }
                        }
                    }

                    Label {
                        objectName: "narrowSelection"
                        Layout.fillWidth: true
                        text: backend.narrowLabel !== "" ? qsTr("Selected: %1").arg(backend.narrowLabel) : qsTr("No font selected")
                        color: theme.colors.muted || theme.foreground
                        elide: Text.ElideRight
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: theme.colors.lighter_background || theme.background
                        border.color: theme.colors.selection
                        border.width: 1
                        radius: Math.min(4, theme.radius)
                        clip: true

                        ListView {
                            id: narrowList
                            objectName: "narrowList"
                            anchors.fill: parent
                            anchors.margins: 4
                            clip: true
                            spacing: 2
                            model: win.narrowMatches
                            ScrollBar.vertical: ScrollBar { }

                            delegate: Rectangle {
                                id: narrowRow
                                required property var modelData
                                width: ListView.view.width
                                height: 38
                                radius: Math.min(4, theme.radius)
                                color: backend.narrowKey === modelData.key ? theme.colors.selection : "transparent"

                                Label {
                                    anchors.left: parent.left
                                    anchors.right: narrowBadges.left
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: modelData.family + "  ·  " + modelData.style
                                    elide: Text.ElideRight
                                }

                                Row {
                                    id: narrowBadges
                                    anchors.right: parent.right
                                    anchors.rightMargin: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 4

                                    Rectangle {
                                        visible: narrowRow.modelData.mono
                                        radius: Math.min(4, theme.radius)
                                        color: theme.accent
                                        implicitWidth: narrowMonoLabel.implicitWidth + 8
                                        implicitHeight: narrowMonoLabel.implicitHeight + 4

                                        Label {
                                            id: narrowMonoLabel
                                            anchors.centerIn: parent
                                            text: qsTr("Mono")
                                            color: theme.accentForeground
                                            font.pixelSize: 10
                                            font.bold: true
                                        }
                                    }
                                }

                                TapHandler {
                                    onTapped: backend.selectNarrow(narrowRow.modelData.key)
                                }
                            }
                        }

                        Label {
                            anchors.centerIn: parent
                            visible: narrowList.count === 0
                            text: qsTr("No fonts match")
                            color: theme.colors.muted || theme.foreground
                        }
                    }
                }

                // Output: name, Mix, status, and the preview.
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 380
                    Layout.minimumWidth: 300
                    spacing: 10

                    Label {
                        text: qsTr("Output family name")
                        font.bold: true
                    }

                    TextField {
                        id: familyField
                        objectName: "familyField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Family name")
                        text: backend.family
                        maximumLength: 120
                        selectByMouse: true
                        onTextEdited: backend.family = text
                        Keys.onPressed: function (event) {
                            if (event.key === Qt.Key_Escape) {
                                focus = false
                                event.accepted = true
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        Button {
                            id: mixButton
                            objectName: "mixButton"
                            text: backend.busy ? qsTr("Mixing…") : qsTr("Mix")
                            highlighted: true
                            enabled: backend.canMix
                            Material.roundedScale: theme.radius
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.mix()
                            // A highlighted button's Material caption ignores
                            // Material.foreground, so draw it on the accent.
                            contentItem: Label {
                                text: mixButton.text
                                font: mixButton.font
                                color: theme.accentForeground
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }

                        Label {
                            objectName: "statusLabel"
                            Layout.fillWidth: true
                            visible: !backend.busy && backend.error === ""
                            text: backend.resultSpacing === 100
                                  ? qsTr("Installed — fontconfig spacing 100")
                                  : qsTr("Space mixes the selected fonts")
                            color: backend.resultSpacing === 100
                                   ? (theme.colors.green || theme.accent)
                                   : (theme.colors.muted || theme.foreground)
                            elide: Text.ElideRight
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: backend.busy
                        spacing: 10

                        ProgressBar {
                            objectName: "progress"
                            Layout.fillWidth: true
                            from: 0
                            to: 100
                            value: backend.progress
                        }

                        Label {
                            text: win.stageText(backend.stage) + " " + backend.progress + "%"
                            elide: Text.ElideRight
                        }
                    }

                    Label {
                        objectName: "errorLabel"
                        Layout.fillWidth: true
                        visible: backend.error !== ""
                        text: qsTr("Mix failed: %1").arg(backend.error)
                        color: theme.colors.red || theme.foreground
                        wrapMode: Text.Wrap
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: theme.colors.lighter_background || theme.background
                        border.color: theme.colors.selection
                        border.width: 1
                        radius: theme.radius

                        ColumnLayout {
                            anchors.fill: parent
                            anchors.margins: 18
                            spacing: 10

                            Label {
                                Layout.fillWidth: true
                                text: backend.previewFamily !== ""
                                      ? qsTr("Preview — %1").arg(backend.resultFamily)
                                      : qsTr("Preview")
                                color: theme.colors.muted || theme.foreground
                                elide: Text.ElideRight
                            }

                            Label {
                                objectName: "preview"
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                text: backend.previewFamily !== ""
                                      ? win.sampleText
                                      : qsTr("The mixed font appears here after you press Mix.")
                                font.family: backend.previewFamily
                                font.pixelSize: 18
                                wrapMode: Text.Wrap
                                verticalAlignment: Text.AlignTop
                                color: theme.foreground
                            }

                            Label {
                                objectName: "resultPath"
                                Layout.fillWidth: true
                                visible: backend.resultPath !== ""
                                text: backend.resultPath
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 11
                                elide: Text.ElideMiddle
                            }
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24

        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            // While the modal popup holds the keyboard, the window's Shortcuts
            // don't see keys, so the sheet closes itself on F1 or ?.
            focus: true
            Keys.onPressed: function (event) {
                if (event.key === Qt.Key_F1 || event.text === "?") {
                    help.close()
                    event.accepted = true
                }
            }
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Space", action: qsTr("Mix the selected fonts") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "F1", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 72
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }

                    Label { text: modelData.action }
                }
            }
        }
    }
}
