import QtQuick
import QtQuick.Controls

// BoxoLight: the main (filled) and the secondary (outlined) button
Button {
    id: control

    property bool primary: true
    property bool danger: false

    implicitHeight: 44
    leftPadding: 22
    rightPadding: 22
    topPadding: 0
    bottomPadding: 0
    font.pointSize: 11
    font.bold: true
    hoverEnabled: true

    contentItem: Label {
        text: control.text
        font: control.font
        color: control.primary ? "#FFFFFF" : (control.danger ? "#FF8A8A" : "#CFE6FA")
        opacity: control.enabled ? 1.0 : 0.45
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Rectangle {
        implicitWidth: 80
        radius: 12
        opacity: control.enabled ? 1.0 : 0.4
        border.width: control.primary ? 0 : 1
        border.color: control.visualFocus ? "#4FA3E3" : (control.danger ? "#5A2E36" : "#27405C")
        color: control.primary ? "#4FA3E3" : (control.down ? "#0F1B29" : (control.hovered ? "#1D3047" : "#16263A"))
        scale: control.down ? 0.98 : 1.0
        Behavior on color { ColorAnimation { duration: 110 } }
        Behavior on opacity { NumberAnimation { duration: 110 } }
        Behavior on scale { NumberAnimation { duration: 80 } }

        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            visible: control.primary
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: control.down ? "#3A8ACB" : (control.hovered ? "#62B5F4" : "#4FA3E3") }
                GradientStop { position: 1.0; color: control.down ? "#2F62BD" : (control.hovered ? "#4C8DF0" : "#3B7BE0") }
            }
        }
    }
}
