import QtQuick 2.9
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3

// BoxoLight: asks for a name. ask() remembers what to do with the answer.
NavigableDialog {
    id: dialog
    width: Math.min(window.width - 60, 460)
    padding: 26

    property string heading: ""
    property string hint: ""
    property var callback: null

    function ask(headingText, hintText, value, onDone) {
        heading = headingText
        hint = hintText
        callback = onDone
        nameField.text = value
        open()
        nameField.forceActiveFocus()
        nameField.selectAll()
    }

    function finish() {
        var done = callback
        callback = null
        close()
        if (done) {
            done(nameField.text.trim())
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        Label {
            Layout.fillWidth: true
            text: dialog.heading
            font.pointSize: 15
            font.bold: true
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            visible: dialog.hint.length > 0
            text: dialog.hint
            wrapMode: Text.Wrap
            opacity: 0.65
            font.pointSize: 10
        }

        TextField {
            id: nameField
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            font.pointSize: 13
            leftPadding: 14
            rightPadding: 14
            topPadding: 0
            bottomPadding: 0
            verticalAlignment: TextInput.AlignVCenter
            selectByMouse: true
            maximumLength: 60

            background: Rectangle {
                radius: 12
                color: "#0B121C"
                border.width: nameField.activeFocus ? 2 : 1
                border.color: nameField.activeFocus ? "#4FA3E3" : "#27405C"
            }

            Keys.onReturnPressed: dialog.finish()
            Keys.onEnterPressed: dialog.finish()
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 10

            BoxoButton {
                Layout.fillWidth: true
                text: qsTr("Save")
                onClicked: dialog.finish()
            }

            BoxoButton {
                Layout.fillWidth: true
                primary: false
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
        }
    }
}
