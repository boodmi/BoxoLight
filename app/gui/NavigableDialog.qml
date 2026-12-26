import QtQuick
import QtQuick.Controls

Dialog {
    modal: true
    anchors.centerIn: Overlay.overlay

    enter: Transition {
        ParallelAnimation {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 140 }
            NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: 140; easing.type: Easing.OutCubic }
        }
    }
    exit: Transition {
        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 100 }
    }

    // BoxoLight: same look as the panels of the main window
    background: Rectangle {
        radius: 16
        color: "#121E2D"
        border.width: 1
        border.color: "#27405C"
    }

    onClosed: {
        // We must force focus back to the last item. If we don't,
        // gamepad and keyboard navigation will break after a
        // dialog appears.
        stackView.forceActiveFocus()
    }
}
