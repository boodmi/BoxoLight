import QtQuick
import QtQuick.Controls

// BoxoLight: a setting with a few answers. "options" is a list of
// { text, val }; a change of the language builds it anew.
SettingRow {
    id: row

    property var options: []
    property var value
    signal chosen(var val)

    function sync() {
        for (var i = 0; i < options.length; i++) {
            if (options[i].val === value) {
                combo.currentIndex = i
                return
            }
        }
        combo.currentIndex = options.length > 0 ? 0 : -1
    }

    onValueChanged: sync()
    Component.onCompleted: sync()

    BoxoCombo {
        id: combo
        textRole: "text"
        model: row.options
        onModelChanged: row.sync()
        onActivated: row.chosen(row.options[currentIndex].val)
    }
}
