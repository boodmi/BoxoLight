import QtQuick 2.9
import QtQuick.Controls 2.2

// BoxoLight: a group of settings, drawn like the cards of the other pages
GroupBox {
    id: card

    property string heading: ""

    padding: 20
    topPadding: 56
    font.pointSize: 11

    background: Rectangle {
        radius: 16
        color: "#121E2D"
        border.width: 1
        border.color: "#1D2C40"
    }

    label: Label {
        x: 20
        y: 18
        width: card.width - 40
        text: card.heading
        font.pointSize: 13
        font.bold: true
        color: "#EAF4FC"
        elide: Text.ElideRight
    }
}
