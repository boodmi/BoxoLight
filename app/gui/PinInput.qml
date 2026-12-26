import QtQuick
import QtQuick.Controls

// BoxoLight: four boxes for the four digits of a PIN
FocusScope {
    id: pinInput

    property alias text: input.text
    property bool active: true
    readonly property bool complete: input.text.length === 4

    signal accepted()

    function clear() {
        input.text = ""
    }

    implicitWidth: row.width
    implicitHeight: row.height
    opacity: active ? 1.0 : 0.45

    TextInput {
        id: input
        anchors.fill: parent
        opacity: 0
        focus: true
        enabled: pinInput.active
        maximumLength: 4
        inputMethodHints: Qt.ImhDigitsOnly
        validator: RegularExpressionValidator { regularExpression: /\d{0,4}/ }
        cursorVisible: false
        onAccepted: {
            if (pinInput.complete) {
                pinInput.accepted()
            }
        }
    }

    Row {
        id: row
        spacing: 10

        Repeater {
            model: 4

            Rectangle {
                readonly property bool current: input.activeFocus && pinInput.active &&
                                                index === Math.min(input.text.length, 3)

                width: 52
                height: 64
                radius: 14
                color: "#0B121C"
                border.width: current ? 2 : 1
                border.color: current ? "#4FA3E3" : (index < input.text.length ? "#3A6FA0" : "#27405C")

                Label {
                    anchors.centerIn: parent
                    text: input.text.charAt(index)
                    font.pointSize: 24
                    font.bold: true
                }

                Rectangle {
                    visible: parent.current && input.text.length === index
                    anchors.centerIn: parent
                    width: 2
                    height: 26
                    color: "#4FA3E3"

                    SequentialAnimation on opacity {
                        running: parent.visible
                        loops: Animation.Infinite
                        NumberAnimation { to: 0; duration: 500 }
                        NumberAnimation { to: 1; duration: 500 }
                    }
                }
            }
        }
    }

    MouseArea {
        anchors.fill: parent
        enabled: pinInput.active
        cursorShape: Qt.IBeamCursor
        onClicked: input.forceActiveFocus()
    }
}
