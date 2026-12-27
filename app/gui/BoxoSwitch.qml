import QtQuick
import QtQuick.Controls

// BoxoLight: a switch. It shows "value" and says when it was flipped; the
// owner changes the value, so the two cannot drift apart.
AbstractButton {
    id: control

    property bool value: false
    signal flipped(bool on)

    implicitWidth: 46
    implicitHeight: 26
    hoverEnabled: true
    activeFocusOnTab: true
    opacity: enabled ? 1.0 : 0.5

    onClicked: flipped(!value)
    Keys.onSpacePressed: flipped(!value)
    Keys.onReturnPressed: flipped(!value)
    Keys.onEnterPressed: flipped(!value)

    background: Rectangle {
        radius: height / 2
        color: control.value ? "#2F8FDD" : "#1B2A3D"
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus ? "#8CC6F2" : (control.value ? "#2F8FDD" : "#2B3E57")
        Behavior on color { ColorAnimation { duration: 140 } }

        Rectangle {
            width: 20
            height: 20
            radius: 10
            y: 3
            x: control.value ? parent.width - width - 3 : 3
            color: control.value ? "#FFFFFF" : (control.hovered ? "#A9BBCE" : "#8196AD")
            Behavior on x { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
            Behavior on color { ColorAnimation { duration: 140 } }
        }
    }
}
