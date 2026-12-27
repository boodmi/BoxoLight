import QtQuick
import QtQuick.Controls

import StreamingPreferences 1.0

// BoxoLight: a setting that is on or off. "pref" names the property of the
// preferences it keeps; "inverted" is for the ones stored the other way round.
SettingRow {
    id: row

    property string pref: ""
    property bool inverted: false
    property bool on: pref.length > 0 ? (StreamingPreferences[pref] !== inverted) : false
    signal changed(bool on)

    BoxoSwitch {
        value: row.on && row.enabled
        onFlipped: function(on) {
            if (row.pref.length > 0) {
                StreamingPreferences[row.pref] = (on !== row.inverted)
            }
            row.changed(on)
        }
    }
}
