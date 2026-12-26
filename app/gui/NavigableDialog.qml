import QtQuick 2.0
import QtQuick.Controls 2.5

Dialog {
    modal: true
    anchors.centerIn: Overlay.overlay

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
