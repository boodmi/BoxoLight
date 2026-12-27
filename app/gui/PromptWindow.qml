import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtQuick.Controls.Material

// BoxoLight: somebody asks to connect to this computer. A small window in the
// upper right corner: who it is, the code to tell them, yes and no.
Window {
    id: prompt

    property var request: ({})
    readonly property bool has: request.id !== undefined
    // A device the user lets in without a question has come: told, not asked
    readonly property bool notice: request.notice === true
    readonly property string code: request.code || ""
    property int misses: 0

    width: 348
    height: 232
    x: Screen.virtualX + Screen.width - width - 22
    y: Screen.virtualY + 46
    visible: true
    color: "transparent"
    title: "BoxoLight"
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.Tool

    function refresh() {
        var state = bridge.poll()
        if (state.id !== undefined) {
            misses = 0
            request = state
        }
        else if (++misses >= 2 && promptShot.length === 0) {
            // Answered, withdrawn or out of time
            Qt.quit()
        }
    }

    Component.onCompleted: refresh()

    Timer {
        interval: 400
        running: true
        repeat: true
        onTriggered: prompt.refresh()
    }

    Rectangle {
        anchors.fill: parent
        radius: 16
        color: "#101B29"
        border.width: 1
        border.color: "#2C5278"

        // The window is dragged by any free spot
        MouseArea {
            anchors.fill: parent
            onPressed: prompt.startSystemMove()
        }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 18
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                Image {
                    Layout.preferredHeight: 38
                    Layout.preferredWidth: 38 * 293 / 320
                    source: "qrc:/res/boxolith.png"
                    smooth: true
                    mipmap: true
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1

                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        font.pointSize: 12
                        font.bold: true
                        color: "#EAF4FC"
                        text: prompt.request.name || qsTr("Device")
                    }

                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideMiddle
                        textFormat: Text.PlainText
                        font.pointSize: 9
                        opacity: 0.65
                        text: (prompt.request.user ? prompt.request.user + " · " : "") + (prompt.request.address || "")
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                font.pointSize: 9
                opacity: 0.6
                wrapMode: Text.Wrap
                maximumLineCount: 3
                text: prompt.notice ? qsTr("A trusted device connects without asking — this is how you set it up.")
                    : prompt.code.length > 0 ? (prompt.request.trusted ? qsTr("Trusted. Wants to connect. The code for it:")
                                                                       : qsTr("Wants to connect. The code for it:"))
                    : qsTr("Wants to connect. Too many wrong codes — it can be let in only with the button.")
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: prompt.code.length === 0
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                visible: prompt.code.length > 0
                radius: 12
                color: "#0B121C"
                border.width: 1
                border.color: "#27405C"

                Label {
                    anchors.centerIn: parent
                    font.pointSize: 22
                    font.bold: true
                    font.letterSpacing: 6
                    color: "#4FA3E3"
                    text: {
                        var code = prompt.code
                        return code.length === 6 ? code.substring(0, 3) + " " + code.substring(3) : code
                    }
                }

                // How long the question stays
                Rectangle {
                    anchors.left: parent.left
                    anchors.bottom: parent.bottom
                    anchors.leftMargin: 12
                    anchors.bottomMargin: 5
                    height: 2
                    radius: 1
                    color: "#2C5278"
                    width: (parent.width - 24) * Math.min(1, (prompt.request.left || 0) / 120)
                    Behavior on width { NumberAnimation { duration: 400 } }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                BoxoButton {
                    Layout.fillWidth: true
                    implicitHeight: 38
                    primary: false
                    danger: true
                    text: prompt.notice ? qsTr("Disconnect", "someone else") : qsTr("Decline")
                    enabled: prompt.has
                    onClicked: {
                        bridge.answer(prompt.request.id, false)
                        prompt.refresh()
                    }
                }

                BoxoButton {
                    Layout.fillWidth: true
                    implicitHeight: 38
                    text: prompt.notice ? qsTr("OK") : qsTr("Confirm")
                    enabled: prompt.has
                    onClicked: {
                        bridge.answer(prompt.request.id, true)
                        prompt.refresh()
                    }
                }
            }
        }
    }
}
