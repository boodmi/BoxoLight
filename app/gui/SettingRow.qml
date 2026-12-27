import QtQuick
import QtQuick.Controls

// BoxoLight: one setting. What it is and what it does on the left, the
// control on the right - or under the text, when it needs the width.
Item {
    id: row

    property string title: ""
    property string description: ""
    property bool below: false
    default property alias control: slot.data

    width: parent ? parent.width : 0
    height: visible ? (below ? texts.height + slot.height + 34 : Math.max(texts.height, slot.height) + 26) : 0

    // A line between the rows of one card
    Rectangle {
        visible: row.y > 1
        width: parent.width
        height: 1
        color: "#1B2A3D"
    }

    Column {
        id: texts
        y: row.below ? 13 : Math.round((row.height - height) / 2)
        width: row.below ? row.width : Math.max(120, row.width - slot.width - 20)
        spacing: 3
        opacity: row.enabled ? 1.0 : 0.45

        Label {
            width: parent.width
            text: row.title
            font.pointSize: 11
            wrapMode: Text.Wrap
        }

        Label {
            width: parent.width
            visible: text.length > 0
            text: row.description
            font.pointSize: 9
            color: "#8FA3B8"
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }
    }

    Row {
        id: slot
        spacing: 10
        x: row.below ? 0 : row.width - width
        y: row.below ? texts.y + texts.height + 8 : Math.round((row.height - height) / 2)
    }
}
