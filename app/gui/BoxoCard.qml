import QtQuick

// BoxoLight: the rounded panel everything sits on
Rectangle {
    default property alias content: inner.data
    property int padding: 22

    radius: 16
    color: "#121E2D"
    border.width: 1
    border.color: "#1D2C40"
    implicitHeight: inner.childrenRect.height + 2 * padding

    Item {
        id: inner
        anchors.fill: parent
        anchors.margins: parent.padding
    }
}
