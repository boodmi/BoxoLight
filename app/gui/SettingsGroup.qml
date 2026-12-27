import QtQuick
import QtQuick.Controls

// BoxoLight: a card of the settings: a heading and the rows under it
Rectangle {
    id: group

    property string heading: ""
    default property alias content: inner.data

    width: parent ? parent.width : 0
    height: inner.y + inner.height + 10
    radius: 16
    color: "#121E2D"
    border.width: 1
    border.color: "#1D2C40"

    Label {
        id: head
        x: 22
        y: 16
        width: parent.width - 44
        visible: text.length > 0
        text: group.heading
        font.pointSize: 9
        font.bold: true
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 1.1
        color: "#6FB4EC"
        elide: Text.ElideRight
    }

    Column {
        id: inner
        x: 22
        y: head.visible ? head.y + head.height + 6 : 8
        width: parent.width - 44
    }
}
