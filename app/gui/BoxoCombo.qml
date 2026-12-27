import QtQuick
import QtQuick.Controls

import SdlGamepadKeyNavigation 1.0
import SystemProperties 1.0

// BoxoLight: a list to choose from, as wide as its longest entry
ComboBox {
    implicitContentWidthPolicy: ComboBox.WidestText
    font.pointSize: 10

    popup.onAboutToShow: {
        // Switch to normal navigation for combo boxes
        SdlGamepadKeyNavigation.setUiNavMode(false)

        if (SystemProperties.usesMaterial3Theme) {
            popup.background.color = "#1B2A3D"
        }
    }

    popup.onAboutToHide: {
        SdlGamepadKeyNavigation.setUiNavMode(true)
    }

    Keys.onLeftPressed: decrementCurrentIndex()
    Keys.onRightPressed: incrementCurrentIndex()
}
