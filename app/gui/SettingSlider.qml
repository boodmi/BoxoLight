import QtQuick
import QtQuick.Controls

// BoxoLight: a setting with a slider and its number next to it
SettingRow {
    id: row

    property alias from: slider.from
    property alias to: slider.to
    property alias stepSize: slider.stepSize
    property real value: 0
    property string unit: "%"
    signal moved(real value)

    Slider {
        id: slider
        anchors.verticalCenter: parent.verticalCenter
        width: 200
        snapMode: Slider.NoSnap
        value: row.value
        onMoved: row.moved(stepSize > 0 ? Math.round(value / stepSize) * stepSize : value)
    }

    Label {
        anchors.verticalCenter: parent.verticalCenter
        width: 48
        horizontalAlignment: Text.AlignRight
        text: Math.round(row.value) + row.unit
        font.pointSize: 10
        color: "#8FA3B8"
    }
}
