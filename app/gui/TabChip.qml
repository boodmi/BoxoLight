import QtQuick
import QtQuick.Controls

// BoxoLight: a pill that switches between the parts of a page
AbstractButton {
    id: tab

    property bool selected: false
    property int sidePadding: 16

    hoverEnabled: true
    implicitHeight: 36
    implicitWidth: tabLabel.implicitWidth + 2 * sidePadding

    background: Rectangle {
        radius: 18
        color: tab.selected ? "#17304A" : (tab.hovered || tab.visualFocus ? "#101C2B" : "transparent")
        Behavior on color { ColorAnimation { duration: 120 } }
        border.width: 1
        border.color: tab.selected ? "#2C5278" : "transparent"
    }

    contentItem: Label {
        id: tabLabel
        text: tab.text
        font.pointSize: 10
        font.bold: tab.selected
        opacity: tab.selected ? 1.0 : 0.6
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
}
