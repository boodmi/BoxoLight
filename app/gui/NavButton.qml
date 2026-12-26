import QtQuick
import QtQuick.Controls

// BoxoLight: an entry of the side menu
AbstractButton {
    id: control

    property string iconSource
    property bool selected: false
    property bool badge: false

    function activate() {
        clicked()
    }

    implicitWidth: 104
    implicitHeight: 74
    hoverEnabled: true
    activeFocusOnTab: true

    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()

    background: Item {
        Rectangle {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 3
            anchors.bottomMargin: 3
            radius: 14
            color: control.selected ? "#17304A" : (control.hovered || control.visualFocus ? "#101C2B" : "transparent")
            Behavior on color { ColorAnimation { duration: 140 } }
            border.width: control.visualFocus ? 1 : 0
            border.color: "#4FA3E3"
        }

        Rectangle {
            visible: control.selected
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: 28
            radius: 2
            color: "#4FA3E3"
        }
    }

    contentItem: Item {
        Image {
            id: icon
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            anchors.topMargin: 14
            width: 26
            height: 26
            sourceSize.width: 52
            sourceSize.height: 52
            source: control.iconSource
            opacity: control.selected ? 1.0 : 0.6
            Behavior on opacity { NumberAnimation { duration: 140 } }

            Rectangle {
                visible: control.badge
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.rightMargin: -5
                anchors.topMargin: -3
                width: 11
                height: 11
                radius: 6
                color: "#FFC857"
                border.width: 2
                border.color: "#080D15"
            }
        }

        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: icon.bottom
            anchors.topMargin: 5
            width: parent.width - 8
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: control.text
            font.pointSize: 8
            opacity: control.selected ? 1.0 : 0.6
        }
    }
}
