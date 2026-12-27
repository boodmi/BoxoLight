import BoxoUpdater 1.0
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

import StreamingPreferences 1.0
import ComputerManager 1.0
import SdlGamepadKeyNavigation 1.0
import SystemProperties 1.0

// BoxoLight: the settings. The categories are on the left, the settings of
// the chosen one on the right: a card per subject, a row per setting.
Item {
    id: settingsPage
    objectName: qsTr("Settings")

    signal languageChanged()

    // The Mac version only connects to other computers
    readonly property bool hostSide: Qt.platform.os !== "osx"
    readonly property var categories: {
        var list = [qsTr("Picture"), qsTr("Sound"), qsTr("Input"), qsTr("Session"),
                    qsTr("Program"), qsTr("Advanced")]
        if (hostSide) {
            list.push(qsTr("Security"))
        }
        return list
    }

    // 0 picture, 1 sound, 2 input, 3 session, 4 program, 5 advanced, 6 security
    readonly property int section: Math.max(0, Math.min(window.settingsSection, categories.length - 1))
    onSectionChanged: flick.contentY = 0

    property alias contentY: flick.contentY

    function isChildOfFlickable(item) {
        while (item) {
            if (item.parent === flick.contentItem) {
                return true
            }

            item = item.parent
        }
        return false
    }

    Window.onActiveFocusItemChanged: {
        var item = Window.activeFocusItem
        if (item) {
            // Ignore non-child elements like the toolbar buttons
            if (!isChildOfFlickable(item)) {
                return
            }

            // Map the focus item's position into our content item's coordinate space
            var pos = item.mapToItem(flick.contentItem, 0, 0)

            // Ensure some extra space is visible around the element we're scrolling to
            var scrollMargin = flick.height > 100 ? 50 : 0

            if (pos.y - scrollMargin < flick.contentY) {
                autoScrollAnimation.from = flick.contentY
                autoScrollAnimation.to = Math.max(pos.y - scrollMargin, 0)
                autoScrollAnimation.start()
            }
            else if (pos.y + item.height + scrollMargin > flick.contentY + flick.height) {
                autoScrollAnimation.from = flick.contentY
                autoScrollAnimation.to = Math.max(0, Math.min(pos.y + item.height + scrollMargin - flick.height,
                                                              flick.contentHeight - flick.height))
                autoScrollAnimation.start()
            }
        }
    }

    StackView.onActivated: {
        // This enables Tab and BackTab based navigation rather than arrow keys.
        // It is required to shift focus between controls on the settings page.
        SdlGamepadKeyNavigation.setUiNavMode(true)

        // Highlight the first item if a gamepad is connected
        if (SdlGamepadKeyNavigation.getConnectedGamepads() > 0 && section === 0) {
            resolutionComboBox.forceActiveFocus(Qt.TabFocus)
        }
    }

    StackView.onDeactivating: {
        SdlGamepadKeyNavigation.setUiNavMode(false)

        // Save the prefs so the Session can observe the changes
        StreamingPreferences.save()
    }

    Component.onDestruction: {
        // Also save preferences on destruction, since we won't get a
        // deactivating callback if the user just closes the program
        StreamingPreferences.save()
    }

    // --- The categories ---
    Column {
        id: categoryList
        x: 20
        y: 4
        width: 188
        spacing: 2

        Repeater {
            model: settingsPage.categories

            AbstractButton {
                id: categoryButton
                readonly property bool selected: settingsPage.section === index

                width: categoryList.width
                height: 40
                hoverEnabled: true
                activeFocusOnTab: true
                text: modelData
                onClicked: window.settingsSection = index
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()

                background: Rectangle {
                    radius: 12
                    color: categoryButton.selected ? "#17304A"
                                                   : (categoryButton.hovered || categoryButton.visualFocus ? "#101C2B" : "transparent")
                    Behavior on color { ColorAnimation { duration: 120 } }
                    border.width: categoryButton.visualFocus ? 1 : 0
                    border.color: "#4FA3E3"

                    Rectangle {
                        visible: categoryButton.selected
                        anchors.verticalCenter: parent.verticalCenter
                        x: 0
                        width: 3
                        height: 18
                        radius: 2
                        color: "#4FA3E3"
                    }
                }

                contentItem: Label {
                    leftPadding: 16
                    text: categoryButton.text
                    font.pointSize: 11
                    font.bold: categoryButton.selected
                    opacity: categoryButton.selected ? 1.0 : 0.65
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
            }
        }
    }

    Flickable {
        id: flick
        anchors.left: categoryList.right
        anchors.leftMargin: 20
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        contentWidth: width
        contentHeight: content.height + 28

        ScrollBar.vertical: ScrollBar {}

        NumberAnimation on contentY {
            id: autoScrollAnimation
            duration: 100
        }

        Column {
            id: content
            y: 4
            width: Math.min(flick.width - 28, 860)

            // ================= Picture =================
            Column {
                visible: settingsPage.section === 0
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Quality")

                    SettingRow {
                        below: true
                        title: qsTr("Picture quality")
                        description: {
                            switch (StreamingPreferences.qualityPreset) {
                            case 0: return qsTr("For slow or mobile internet. Uses less traffic, the picture is a bit blurrier.")
                            case 1: return qsTr("Suits most connections.")
                            case 2: return qsTr("For a local network or fast internet. The sharpest picture.")
                            default: return qsTr("You set the speed yourself with the slider below.")
                            }
                        }

                        Repeater {
                            model: [qsTr("Performance"), qsTr("Balance"), qsTr("Quality"), qsTr("Custom")]

                            TabChip {
                                sidePadding: 14
                                implicitHeight: 34
                                text: modelData
                                selected: StreamingPreferences.qualityPreset === index
                                onClicked: {
                                    StreamingPreferences.qualityPreset = index
                                    slider.applyPreset()
                                }
                            }
                        }
                    }

                    SettingRow {
                        title: qsTr("Stream bitrate: %1 Mbps").arg(slider.value / 1000.0)
                        description: qsTr("The higher, the sharper the picture and the faster the internet it needs. Can be changed during a session from the remote.")

                        Slider {
                            id: slider

                            // The presets follow the resolution; the user's own number stays
                            function applyPreset() {
                                StreamingPreferences.autoAdjustBitrate = StreamingPreferences.qualityPreset < 3
                                if (StreamingPreferences.qualityPreset < 3) {
                                    var kbps = StreamingPreferences.presetBitrate(StreamingPreferences.qualityPreset,
                                                                                  StreamingPreferences.width,
                                                                                  StreamingPreferences.height,
                                                                                  StreamingPreferences.fps,
                                                                                  StreamingPreferences.enableYUV444)
                                    StreamingPreferences.bitrateKbps = Math.max(from, Math.min(kbps, to))
                                    value = StreamingPreferences.bitrateKbps
                                }
                            }

                            value: StreamingPreferences.bitrateKbps

                            stepSize: 500
                            from: 500
                            to: StreamingPreferences.unlockBitrate ? 500000 : 150000

                            snapMode: "SnapOnRelease"
                            width: Math.max(200, Math.min(360, content.width - 420))

                            onValueChanged: {
                                StreamingPreferences.bitrateKbps = value
                            }

                            onMoved: {
                                // Touched by hand: it is the user's own now
                                StreamingPreferences.qualityPreset = 3
                                StreamingPreferences.autoAdjustBitrate = false
                            }
                        }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Size and frame rate")

                    SettingChoice {
                        title: qsTr("Picture size")
                        description: {
                            switch (StreamingPreferences.resolutionMode) {
                            case StreamingPreferences.RM_WINDOW:
                                return qsTr("The picture matches the window. Resize the window and the picture adjusts.")
                            case StreamingPreferences.RM_HOST:
                                return qsTr("The same resolution as the screen of the other computer.")
                            default:
                                return qsTr("Always the resolution chosen below.")
                            }
                        }
                        options: [
                            { text: qsTr("Fixed"), val: StreamingPreferences.RM_FIXED },
                            { text: qsTr("As the window"), val: StreamingPreferences.RM_WINDOW },
                            { text: qsTr("As on that computer"), val: StreamingPreferences.RM_HOST }
                        ]
                        value: StreamingPreferences.resolutionMode
                        onChosen: function(val) { StreamingPreferences.resolutionMode = val }
                    }

                    SettingRow {
                        title: qsTr("Resolution")
                        enabled: StreamingPreferences.resolutionMode !== StreamingPreferences.RM_WINDOW
                        description: StreamingPreferences.resolutionMode === StreamingPreferences.RM_FIXED
                                     ? qsTr("The higher, the sharper — and the heavier for the network and both computers.")
                                     : (StreamingPreferences.resolutionMode === StreamingPreferences.RM_HOST
                                        ? qsTr("Used if the other computer did not report the size of its screen.")
                                        : qsTr("Not needed: the size is taken from the window."))

                        AutoResizingComboBox {
                            property int lastIndexValue

                            function addDetectedResolution(friendlyNamePrefix, rect) {
                                var indexToAdd = 0
                                for (var j = 0; j < resolutionComboBox.count; j++) {
                                    var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                    var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                    if (rect.width === existing_width && rect.height === existing_height) {
                                        // Duplicate entry, skip
                                        indexToAdd = -1
                                        break
                                    }
                                    else if (rect.width * rect.height > existing_width * existing_height) {
                                        // Candidate entrypoint after this entry
                                        indexToAdd = j + 1
                                    }
                                }

                                // Insert this display's resolution if it's not a duplicate
                                if (indexToAdd >= 0) {
                                    resolutionListModel.insert(indexToAdd,
                                                               {
                                                                   "text": friendlyNamePrefix+" ("+rect.width+"x"+rect.height+")",
                                                                   "video_width": ""+rect.width,
                                                                   "video_height": ""+rect.height,
                                                                   "is_custom": false
                                                               })
                                }
                            }

                            // ignore setting the index at first, and actually set it when the component is loaded
                            Component.onCompleted: {
                                // Refresh display data before using it to build the list
                                SystemProperties.refreshDisplays()

                                // Add native and safe area resolutions for all attached displays
                                var done = false
                                for (var displayIndex = 0; !done; displayIndex++) {
                                    var screenRect = SystemProperties.getNativeResolution(displayIndex);
                                    var safeAreaRect = SystemProperties.getSafeAreaResolution(displayIndex);

                                    if (screenRect.width === 0) {
                                        // Exceeded max count of displays
                                        done = true
                                        break
                                    }

                                    addDetectedResolution(qsTr("Native"), screenRect)
                                    addDetectedResolution(qsTr("Native (Excluding Notch)"), safeAreaRect)
                                }

                                // Prune resolutions that are over the decoder's maximum
                                var max_pixels = SystemProperties.maximumResolution.width * SystemProperties.maximumResolution.height;
                                if (max_pixels > 0) {
                                    for (var j = 0; j < resolutionComboBox.count; j++) {
                                        var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                        var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                        if (existing_width * existing_height > max_pixels) {
                                            resolutionListModel.remove(j)
                                            j--
                                        }
                                    }
                                }

                                // load the saved width/height, and iterate through the ComboBox until a match is found
                                // and set it to that index.
                                var saved_width = StreamingPreferences.width
                                var saved_height = StreamingPreferences.height
                                var index_set = false
                                for (var i = 0; i < resolutionListModel.count; i++) {
                                    var el_width = parseInt(resolutionListModel.get(i).video_width);
                                    var el_height = parseInt(resolutionListModel.get(i).video_height);

                                    if (saved_width === el_width && saved_height === el_height) {
                                        currentIndex = i
                                        index_set = true
                                        break
                                    }
                                }

                                if (!index_set) {
                                    // We did not find a match. This must be a custom resolution.
                                    resolutionListModel.append({
                                                                   "text": qsTr("Custom")+" ("+StreamingPreferences.width+"x"+StreamingPreferences.height+")",
                                                                   "video_width": ""+StreamingPreferences.width,
                                                                   "video_height": ""+StreamingPreferences.height,
                                                                   "is_custom": true
                                                               })
                                    currentIndex = resolutionListModel.count - 1
                                }
                                else {
                                    resolutionListModel.append({
                                                                   "text": qsTr("Custom"),
                                                                   "video_width": "",
                                                                   "video_height": "",
                                                                   "is_custom": true
                                                               })
                                }

                                // Since we don't call activate() here, we need to trigger
                                // width calculation manually
                                recalculateWidth()

                                lastIndexValue = currentIndex
                            }

                            id: resolutionComboBox
                            maximumWidth: 300
                            textRole: "text"
                            model: ListModel {
                                id: resolutionListModel
                                // Other elements may be added at runtime
                                // based on attached display resolution
                                ListElement {
                                    text: qsTr("720p")
                                    video_width: "1280"
                                    video_height: "720"
                                    is_custom: false
                                }
                                ListElement {
                                    text: qsTr("1080p")
                                    video_width: "1920"
                                    video_height: "1080"
                                    is_custom: false
                                }
                                ListElement {
                                    text: qsTr("1440p")
                                    video_width: "2560"
                                    video_height: "1440"
                                    is_custom: false
                                }
                                ListElement {
                                    text: qsTr("4K")
                                    video_width: "3840"
                                    video_height: "2160"
                                    is_custom: false
                                }
                            }

                            function updateBitrateForSelection() {
                                var selectedWidth = parseInt(resolutionListModel.get(currentIndex).video_width)
                                var selectedHeight = parseInt(resolutionListModel.get(currentIndex).video_height)

                                // Only modify the bitrate if the values actually changed
                                if (StreamingPreferences.width !== selectedWidth || StreamingPreferences.height !== selectedHeight) {
                                    StreamingPreferences.width = selectedWidth
                                    StreamingPreferences.height = selectedHeight

                                    slider.applyPreset()
                                }

                                lastIndexValue = currentIndex
                            }

                            // ::onActivated must be used, as it only listens for when the index is changed by a human
                            onActivated : {
                                if (resolutionListModel.get(currentIndex).is_custom) {
                                    customResolutionDialog.open()
                                }
                                else {
                                    updateBitrateForSelection()
                                }
                            }

                            NavigableDialog {
                                id: customResolutionDialog
                                standardButtons: Dialog.Ok | Dialog.Cancel
                                onOpened: {
                                    // Force keyboard focus on the textbox so keyboard navigation works
                                    widthField.forceActiveFocus()

                                    // standardButton() was added in Qt 5.10, so we must check for it first
                                    if (customResolutionDialog.standardButton) {
                                        customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                    }
                                }

                                onClosed: {
                                    widthField.clear()
                                    heightField.clear()
                                }

                                onRejected: {
                                    resolutionComboBox.currentIndex = resolutionComboBox.lastIndexValue
                                }

                                function isInputValid() {
                                    // If we have text in either textbox that isn't valid,
                                    // reject the input.
                                    if ((!widthField.acceptableInput && widthField.text) ||
                                            (!heightField.acceptableInput && heightField.text)) {
                                        return false
                                    }

                                    // The textboxes need to have text or placeholder text
                                    if ((!widthField.text && !widthField.placeholderText) ||
                                            (!heightField.text && !heightField.placeholderText)) {
                                        return false
                                    }

                                    return true
                                }

                                onAccepted: {
                                    // Reject if there's invalid input
                                    if (!isInputValid()) {
                                        reject()
                                        return
                                    }

                                    var width = widthField.text ? Number.fromLocaleString(Qt.locale(), widthField.text).toString() : widthField.placeholderText
                                    var height = heightField.text ? Number.fromLocaleString(Qt.locale(), heightField.text).toString() : heightField.placeholderText

                                    // Find and update the custom entry
                                    for (var i = 0; i < resolutionListModel.count; i++) {
                                        if (resolutionListModel.get(i).is_custom) {
                                            resolutionListModel.setProperty(i, "video_width", width)
                                            resolutionListModel.setProperty(i, "video_height", height)
                                            resolutionListModel.setProperty(i, "text", qsTr("Custom")+" ("+width+"x"+height+")")

                                            // Now update the bitrate using the custom resolution
                                            resolutionComboBox.currentIndex = i
                                            resolutionComboBox.updateBitrateForSelection()

                                            // Update the combobox width too
                                            resolutionComboBox.recalculateWidth()
                                            break
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Label {
                                        text: qsTr("If one of the computers does not support this resolution, the picture may fail to start.") + "\n"
                                        wrapMode: Label.WordWrap
                                        Layout.maximumWidth: 300
                                    }

                                    Label {
                                        text: qsTr("Your resolution:")
                                        font.bold: true
                                    }

                                    RowLayout {
                                        TextField {
                                            id: widthField
                                            maximumLength: 5
                                            inputMethodHints: Qt.ImhDigitsOnly
                                            placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_width
                                            validator: IntValidator{bottom:256; top:8192}
                                            focus: true

                                            onTextChanged: {
                                                // standardButton() was added in Qt 5.10, so we must check for it first
                                                if (customResolutionDialog.standardButton) {
                                                    customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                                }
                                            }

                                            Keys.onReturnPressed: {
                                                customResolutionDialog.accept()
                                            }

                                            Keys.onEnterPressed: {
                                                customResolutionDialog.accept()
                                            }
                                        }

                                        Label {
                                            text: "x"
                                            font.bold: true
                                        }

                                        TextField {
                                            id: heightField
                                            maximumLength: 5
                                            inputMethodHints: Qt.ImhDigitsOnly
                                            placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_height
                                            validator: IntValidator{bottom:256; top:8192}

                                            onTextChanged: {
                                                // standardButton() was added in Qt 5.10, so we must check for it first
                                                if (customResolutionDialog.standardButton) {
                                                    customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                                }
                                            }

                                            Keys.onReturnPressed: {
                                                customResolutionDialog.accept()
                                            }

                                            Keys.onEnterPressed: {
                                                customResolutionDialog.accept()
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    SettingRow {
                        title: qsTr("Frame rate")
                        description: qsTr("More frames — smoother motion, but more load on the network and both computers.")

                        AutoResizingComboBox {
                            property int lastIndexValue

                            function updateBitrateForSelection() {
                                // Only modify the bitrate if the values actually changed
                                var selectedFps = parseInt(model.get(fpsComboBox.currentIndex).video_fps)
                                if (StreamingPreferences.fps !== selectedFps) {
                                    StreamingPreferences.fps = selectedFps

                                    slider.applyPreset()
                                }

                                lastIndexValue = currentIndex
                            }

                            NavigableDialog {
                                function isInputValid() {
                                    // If we have text that isn't valid, reject the input.
                                    if (!fpsField.acceptableInput && fpsField.text) {
                                        return false
                                    }

                                    // The textbox needs to have text or placeholder text
                                    if (!fpsField.text && !fpsField.placeholderText) {
                                        return false
                                    }

                                    return true
                                }

                                id: customFpsDialog
                                standardButtons: Dialog.Ok | Dialog.Cancel
                                onOpened: {
                                    // Force keyboard focus on the textbox so keyboard navigation works
                                    fpsField.forceActiveFocus()

                                    // standardButton() was added in Qt 5.10, so we must check for it first
                                    if (customFpsDialog.standardButton) {
                                        customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                    }
                                }

                                onClosed: {
                                    fpsField.clear()
                                }

                                onRejected: {
                                    fpsComboBox.currentIndex = fpsComboBox.lastIndexValue
                                }

                                onAccepted: {
                                    // Reject if there's invalid input
                                    if (!isInputValid()) {
                                        reject()
                                        return
                                    }

                                    var fps = fpsField.text ? Number.fromLocaleString(Qt.locale(), fpsField.text).toString() : fpsField.placeholderText

                                    // Find and update the custom entry
                                    for (var i = 0; i < fpsListModel.count; i++) {
                                        if (fpsListModel.get(i).is_custom) {
                                            fpsListModel.setProperty(i, "video_fps", fps)
                                            fpsListModel.setProperty(i, "text", qsTr("Custom (%1 FPS)").arg(fps))

                                            // Now update the bitrate using the custom resolution
                                            fpsComboBox.currentIndex = i
                                            fpsComboBox.updateBitrateForSelection()

                                            // Update the combobox width too
                                            fpsComboBox.recalculateWidth()
                                            break
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Label {
                                        text: qsTr("Your frame rate:")
                                        font.bold: true
                                    }

                                    RowLayout {
                                        TextField {
                                            id: fpsField
                                            maximumLength: 4
                                            inputMethodHints: Qt.ImhDigitsOnly
                                            placeholderText: fpsListModel.get(fpsComboBox.currentIndex).video_fps
                                            validator: IntValidator{bottom:10; top:9999}
                                            focus: true

                                            onTextChanged: {
                                                // standardButton() was added in Qt 5.10, so we must check for it first
                                                if (customFpsDialog.standardButton) {
                                                    customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                                }
                                            }

                                            Keys.onReturnPressed: {
                                                customFpsDialog.accept()
                                            }

                                            Keys.onEnterPressed: {
                                                customFpsDialog.accept()
                                            }
                                        }
                                    }
                                }
                            }

                            function addRefreshRateOrdered(fpsListModel, refreshRate, description, custom) {
                                var indexToAdd = 0
                                for (var j = 0; j < fpsListModel.count; j++) {
                                    var existing_fps = parseInt(fpsListModel.get(j).video_fps);

                                    if (refreshRate === existing_fps || (custom && fpsListModel.get(j).is_custom)) {
                                        // Duplicate entry, skip
                                        indexToAdd = -1
                                        break
                                    }
                                    else if (refreshRate > existing_fps) {
                                        // Candidate entrypoint after this entry
                                        indexToAdd = j + 1
                                    }
                                }

                                // Insert this frame rate if it's not a duplicate
                                if (indexToAdd >= 0) {
                                    // Custom values always go at the end of the list
                                    if (custom) {
                                        indexToAdd = fpsListModel.count
                                    }

                                    fpsListModel.insert(indexToAdd,
                                                        {
                                                            "text": description,
                                                            "video_fps": ""+refreshRate,
                                                            "is_custom": custom
                                                        })
                                }

                                return indexToAdd
                            }

                            function reinitialize() {
                                // Add native refresh rate for all attached displays
                                var done = false
                                for (var displayIndex = 0; !done; displayIndex++) {
                                    var refreshRate = SystemProperties.getRefreshRate(displayIndex);
                                    if (refreshRate === 0) {
                                        // Exceeded max count of displays
                                        done = true
                                        break
                                    }

                                    addRefreshRateOrdered(fpsListModel, refreshRate, qsTr("%1 FPS").arg(refreshRate), false)
                                }

                                var saved_fps = StreamingPreferences.fps
                                var found = false
                                for (var i = 0; i < model.count; i++) {
                                    var el_fps = parseInt(model.get(i).video_fps);

                                    // Look for a matching frame rate
                                    if (saved_fps === el_fps) {
                                        currentIndex = i
                                        found = true
                                        break
                                    }
                                }

                                // If we didn't find one, add a custom frame rate for the current value
                                if (!found) {
                                    currentIndex = addRefreshRateOrdered(model, saved_fps, qsTr("Custom (%1 FPS)").arg(saved_fps), true)
                                }
                                else {
                                    addRefreshRateOrdered(model, "", qsTr("Custom"), true)
                                }

                                recalculateWidth()

                                lastIndexValue = currentIndex
                            }

                            // ignore setting the index at first, and actually set it when the component is loaded
                            Component.onCompleted: {
                                reinitialize()
                                settingsPage.languageChanged.connect(reinitialize)
                            }

                            model: ListModel {
                                id: fpsListModel
                                // Other elements may be added at runtime
                                ListElement {
                                    text: qsTr("30 FPS")
                                    video_fps: "30"
                                    is_custom: false
                                }
                                ListElement {
                                    text: qsTr("60 FPS")
                                    video_fps: "60"
                                    is_custom: false
                                }
                            }

                            id: fpsComboBox
                            maximumWidth: 300
                            textRole: "text"
                            // ::onActivated must be used, as it only listens for when the index is changed by a human
                            onActivated : {
                                if (model.get(currentIndex).is_custom) {
                                    customFpsDialog.open()
                                }
                                else {
                                    updateBitrateForSelection()
                                }
                            }
                        }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Window and frames")

                    SettingChoice {
                        title: qsTr("Session window")
                        description: qsTr("How the desktop of the other computer opens: full screen or in a window.")
                        visible: SystemProperties.hasDesktopEnvironment
                        enabled: !SystemProperties.rendererAlwaysFullScreen
                        options: {
                            var list = [
                                { text: qsTr("Fullscreen"), val: StreamingPreferences.WM_FULLSCREEN },
                                { text: qsTr("Borderless windowed"), val: StreamingPreferences.WM_FULLSCREEN_DESKTOP },
                                { text: qsTr("Windowed"), val: StreamingPreferences.WM_WINDOWED }
                            ]
                            // The one that suits this system goes first
                            for (var i = 0; i < list.length; i++) {
                                if (list[i].val === StreamingPreferences.recommendedFullScreenMode) {
                                    var recommended = list.splice(i, 1)[0]
                                    recommended.text += " " + qsTr("(Recommended)")
                                    list.unshift(recommended)
                                    break
                                }
                            }
                            return list
                        }
                        value: StreamingPreferences.windowMode
                        onChosen: function(val) { StreamingPreferences.windowMode = val }
                    }

                    SettingToggle {
                        title: qsTr("V-Sync")
                        description: qsTr("Removes tearing of the picture. Without it the delay is a bit lower, but tearing may be visible.")
                        pref: "enableVsync"
                    }

                    SettingToggle {
                        title: qsTr("Smooth frames")
                        description: qsTr("Evens out jerks on an unstable connection (Wi-Fi, internet) at the cost of a slightly higher delay.")
                        enabled: StreamingPreferences.enableVsync
                        on: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
                        onChanged: function(on) { StreamingPreferences.framePacing = on }
                    }

                    SettingToggle {
                        title: qsTr("HDR")
                        description: enabled ? qsTr("A wider range of brightness and colours, if the screens of both computers support HDR.")
                                             : qsTr("This computer does not support HDR.")
                        enabled: SystemProperties.supportsHdr
                        on: SystemProperties.supportsHdr && StreamingPreferences.enableHdr
                        onChanged: function(on) { StreamingPreferences.enableHdr = on }
                    }
                }
            }

            // ================= Sound =================
            Column {
                visible: settingsPage.section === 1
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Sound")

                    SettingChoice {
                        title: qsTr("Speakers")
                        description: qsTr("Stereo suits headphones and ordinary speakers.")
                        options: [
                            { text: qsTr("Stereo"), val: StreamingPreferences.AC_STEREO },
                            { text: qsTr("5.1 surround sound"), val: StreamingPreferences.AC_51_SURROUND },
                            { text: qsTr("7.1 surround sound"), val: StreamingPreferences.AC_71_SURROUND }
                        ]
                        value: StreamingPreferences.audioConfig
                        onChosen: function(val) { StreamingPreferences.audioConfig = val }
                    }

                    SettingToggle {
                        title: qsTr("Mute the other computer")
                        description: qsTr("The sound is heard only here, the other computer stays silent. Applies from the next session.")
                        pref: "playAudioOnHost"
                        inverted: true
                    }

                    SettingToggle {
                        title: qsTr("Mute the sound when you switch to another window")
                        description: qsTr("The sound comes back when you return to the session window.")
                        visible: SystemProperties.hasDesktopEnvironment
                        pref: "muteOnFocusLoss"
                    }
                }
            }

            // ================= Input =================
            Column {
                visible: settingsPage.section === 2
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Mouse")

                    SettingToggle {
                        title: qsTr("Desktop mouse")
                        description: qsTr("The cursor moves freely between the session window and your own programs. Turn it off for games: then the window captures the cursor. Switch during a session: Ctrl+Alt+Shift+M.")
                        pref: "absoluteMouseMode"
                    }

                    SettingToggle {
                        title: qsTr("Show your cursor over the picture")
                        description: qsTr("Helps when the other computer does not send its cursor (often on Linux). If you see two cursors, turn it off. Switch during a session: Ctrl+Alt+Shift+C.")
                        pref: "showLocalCursor"
                    }

                    SettingToggle {
                        title: qsTr("Swap left and right mouse buttons")
                        pref: "swapMouseButtons"
                    }

                    SettingToggle {
                        title: qsTr("Reverse mouse scrolling direction")
                        pref: "reverseScrollDirection"
                    }

                    SettingToggle {
                        title: qsTr("Touchscreen as a touchpad")
                        description: qsTr("On: you move the cursor with your finger, as on a laptop touchpad. Off: a tap clicks right where you touched.")
                        pref: "absoluteTouchMode"
                        inverted: true
                    }
                }

                SettingsGroup {
                    heading: qsTr("Keyboard")

                    SettingChoice {
                        title: qsTr("Send system keys to the other computer")
                        description: qsTr("Win, Alt+Tab, Alt+F4 and the like work there, not here. Ctrl+Alt+Del cannot be passed on this way — it is in the menu of the remote.")
                        enabled: SystemProperties.hasDesktopEnvironment
                        options: [
                            { text: qsTr("Never"), val: StreamingPreferences.CSK_OFF },
                            { text: qsTr("In fullscreen"), val: StreamingPreferences.CSK_FULLSCREEN },
                            { text: qsTr("Always"), val: StreamingPreferences.CSK_ALWAYS }
                        ]
                        value: StreamingPreferences.captureSysKeysMode
                        onChosen: function(val) { StreamingPreferences.captureSysKeysMode = val }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Gamepad")

                    SettingToggle {
                        title: qsTr("Swap A/B and X/Y gamepad buttons")
                        description: qsTr("As on Nintendo gamepads.")
                        pref: "swapFaceButtons"
                    }

                    SettingToggle {
                        title: qsTr("Keep a gamepad always connected")
                        description: qsTr("For games that do not notice a gamepad plugged in after they start.")
                        pref: "multiController"
                        inverted: true
                    }

                    SettingToggle {
                        title: qsTr("Move the mouse with the gamepad")
                        description: qsTr("Hold Start to switch the gamepad to the mouse and back.")
                        pref: "gamepadMouse"
                    }

                    SettingToggle {
                        title: qsTr("Gamepad works when the session window is in the background")
                        visible: SystemProperties.hasDesktopEnvironment
                        pref: "backgroundGamepad"
                    }
                }
            }

            // ================= Session =================
            Column {
                visible: settingsPage.section === 3
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Remote")

                    SettingToggle {
                        title: qsTr("Show the remote")
                        description: qsTr("A button over the picture with a menu: full screen, monitor, quality, keys, disconnecting. It can be dragged. Hide and show: Ctrl+Alt+Shift+B.")
                        pref: "showBubble"
                    }

                    SettingSlider {
                        title: qsTr("Size of the remote")
                        enabled: StreamingPreferences.showBubble
                        from: 50
                        to: 200
                        stepSize: 5
                        value: StreamingPreferences.bubbleSize
                        onMoved: function(value) { StreamingPreferences.bubbleSize = value }
                    }

                    SettingSlider {
                        title: qsTr("Opacity when idle")
                        enabled: StreamingPreferences.showBubble
                        from: 10
                        to: 100
                        stepSize: 5
                        value: StreamingPreferences.bubbleIdleOpacity
                        onMoved: function(value) { StreamingPreferences.bubbleIdleOpacity = value }
                    }

                    SettingSlider {
                        title: qsTr("Opacity under the cursor")
                        enabled: StreamingPreferences.showBubble
                        from: 30
                        to: 100
                        stepSize: 5
                        value: StreamingPreferences.bubbleHoverOpacity
                        onMoved: function(value) { StreamingPreferences.bubbleHoverOpacity = value }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Over the picture")

                    SettingToggle {
                        title: qsTr("Show statistics")
                        description: qsTr("Speed, delay and lost frames over the picture. Switch during a session: Ctrl+Alt+Shift+S.")
                        pref: "showPerformanceOverlay"
                    }

                    SettingToggle {
                        title: qsTr("Warn about a bad connection")
                        description: qsTr("A note over the picture when the network cannot keep up.")
                        pref: "connectionWarnings"
                    }

                    SettingToggle {
                        title: qsTr("Warn about unsuitable settings")
                        description: qsTr("For example, when the chosen resolution or codec could not be used.")
                        pref: "configurationWarnings"
                    }
                }

                SettingsGroup {
                    heading: qsTr("Between the computers")

                    SettingToggle {
                        title: qsTr("Shared clipboard and files")
                        description: qsTr("Copy on one computer, paste on the other: text, pictures, files. BoxoLight must be running on the other computer too.")
                        pref: "clipboardSync"
                    }

                    SettingToggle {
                        title: qsTr("Do not let the screen go to sleep during a session")
                        description: qsTr("The screensaver does not start either.")
                        pref: "keepAwake"
                    }

                    SettingToggle {
                        title: qsTr("Show the game in the Discord status")
                        visible: SystemProperties.hasDiscordIntegration
                        pref: "richPresence"
                    }
                }
            }

            // ================= Program =================
            Column {
                visible: settingsPage.section === 4
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Name and language")

                    SettingRow {
                        title: qsTr("Your name")
                        description: qsTr("Shown in the connection request on the other computer. If empty, the user name of the system is used.")

                        TextField {
                            id: loginField
                            width: 220
                            maximumLength: 40
                            selectByMouse: true
                            font.pointSize: 10
                            placeholderText: SystemProperties.userName
                            text: StreamingPreferences.loginName
                            onTextEdited: StreamingPreferences.loginName = text.trim()
                        }
                    }

                    SettingRow {
                        title: qsTr("Language")
                        description: qsTr("You can add your own language — see the project page.")

                        BoxoCombo {
                            id: languageComboBox
                            textRole: "name"

                            // The first entry follows the language of the system
                            function fill() {
                                var list = [{ code: "", name: qsTr("As in the system") }]
                                var languages = StreamingPreferences.languages()
                                for (var i = 0; i < languages.length; i++) {
                                    list.push(languages[i])
                                }
                                model = list

                                var saved = StreamingPreferences.uiLanguage
                                currentIndex = 0
                                for (var j = 0; j < list.length; j++) {
                                    if (list[j].code === saved) {
                                        currentIndex = j
                                    }
                                }
                            }

                            Component.onCompleted: fill()

                            onActivated: {
                                var code = model[currentIndex].code
                                if (code !== StreamingPreferences.uiLanguage) {
                                    StreamingPreferences.uiLanguage = code
                                    fill()
                                    // Lists that were filled once take their texts again
                                    settingsPage.languageChanged()
                                }
                            }
                        }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Window")

                    SettingChoice {
                        title: qsTr("Program window")
                        description: qsTr("How BoxoLight opens.")
                        visible: SystemProperties.hasDesktopEnvironment
                        options: [
                            { text: qsTr("Windowed"), val: StreamingPreferences.UI_WINDOWED },
                            { text: qsTr("Maximized"), val: StreamingPreferences.UI_MAXIMIZED },
                            { text: qsTr("Fullscreen"), val: StreamingPreferences.UI_FULLSCREEN }
                        ]
                        value: StreamingPreferences.uiDisplayMode
                        onChosen: function(val) { StreamingPreferences.uiDisplayMode = val }
                    }

                    SettingChoice {
                        title: qsTr("When the window is closed")
                        description: qsTr("In the tray BoxoLight keeps working, and this computer stays reachable.")
                        options: [
                            { text: qsTr("Ask"), val: "ask" },
                            { text: qsTr("Minimize to the tray"), val: "tray" },
                            { text: qsTr("Close completely"), val: "quit" }
                        ]
                        value: shell.closeAction
                        onChosen: function(val) { shell.closeAction = val }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Updates")

                    SettingRow {
                        title: qsTr("Version %1").arg(updater.currentVersion)
                        description: updater.state === BoxoUpdater.UpToDate ? qsTr("the latest") :
                                     (updater.state === BoxoUpdater.Checking ? qsTr("checking…") :
                                     (updater.latestVersion.length > 0 ? qsTr("%1 is available (section Connection)").arg(updater.latestVersion) :
                                     (updater.state === BoxoUpdater.Failed ? updater.errorText : "")))

                        BoxoButton {
                            primary: false
                            implicitHeight: 36
                            font.pointSize: 10
                            text: qsTr("Check for updates")
                            enabled: updater.state !== BoxoUpdater.Checking && updater.state !== BoxoUpdater.Downloading &&
                                     updater.state !== BoxoUpdater.Installing
                            onClicked: updater.check(true)
                        }
                    }

                    SettingToggle {
                        title: qsTr("Check for updates automatically")
                        on: updater.autoCheck
                        onChanged: function(on) { updater.autoCheck = on }
                    }
                }

                Label {
                    width: parent.width
                    leftPadding: 22
                    rightPadding: 22
                    wrapMode: Text.Wrap
                    font.pointSize: 9
                    opacity: 0.5
                    textFormat: Text.StyledText
                    linkColor: "#7DBBF0"
                    text: qsTr("BoxoLight is free software (GNU GPL v3). It is based on Moonlight, the streaming is done by Sunshine.") +
                          " <a href=\"https://github.com/boodmi/BoxoLight\">" + qsTr("Source code and licenses") + "</a>"
                    onLinkActivated: function(link) { Qt.openUrlExternally(link) }
                }
            }

            // ================= Advanced =================
            Column {
                visible: settingsPage.section === 5
                width: parent.width
                spacing: 14

                SettingsGroup {
                    heading: qsTr("Video")

                    SettingChoice {
                        title: qsTr("Video decoder")
                        description: qsTr("Leave it automatic. Change only if there is no picture or it stutters.")
                        options: [
                            { text: qsTr("Automatic (Recommended)"), val: StreamingPreferences.VDS_AUTO },
                            { text: qsTr("Software only"), val: StreamingPreferences.VDS_FORCE_SOFTWARE },
                            { text: qsTr("Hardware only"), val: StreamingPreferences.VDS_FORCE_HARDWARE }
                        ]
                        value: StreamingPreferences.videoDecoderSelection
                        onChosen: function(val) { StreamingPreferences.videoDecoderSelection = val }
                    }

                    SettingChoice {
                        title: qsTr("Video codec")
                        description: qsTr("Leave it automatic: BoxoLight picks the best one both computers support.")
                        options: [
                            { text: qsTr("Automatic (Recommended)"), val: StreamingPreferences.VCC_AUTO },
                            { text: qsTr("H.264"), val: StreamingPreferences.VCC_FORCE_H264 },
                            { text: qsTr("HEVC (H.265)"), val: StreamingPreferences.VCC_FORCE_HEVC },
                            { text: qsTr("AV1"), val: StreamingPreferences.VCC_FORCE_AV1 }
                        ]
                        value: StreamingPreferences.videoCodecConfig
                        onChosen: function(val) { StreamingPreferences.videoCodecConfig = val }
                    }

                    SettingChoice {
                        title: qsTr("Renderer")
                        visible: SystemProperties.isDarwin
                        options: [
                            { text: qsTr("Automatic (Recommended)"), val: StreamingPreferences.RS_AUTO },
                            { text: "Vulkan", val: StreamingPreferences.RS_VULKAN },
                            { text: "Metal", val: StreamingPreferences.RS_METAL },
                            { text: "AVSampleBufferDisplayLayer", val: StreamingPreferences.RS_AVSBDL }
                        ]
                        value: StreamingPreferences.rendererSelection
                        onChosen: function(val) { StreamingPreferences.rendererSelection = val }
                    }

                    SettingToggle {
                        title: qsTr("Full colour (YUV 4:4:4)")
                        description: qsTr("Small text and thin lines are sharper. Needs more of the network, and not every graphics card can do it.")
                        on: StreamingPreferences.enableYUV444
                        onChanged: function(on) {
                            StreamingPreferences.enableYUV444 = on
                            slider.applyPreset()
                        }
                    }

                    SettingToggle {
                        title: qsTr("Allow speeds above 150 Mbps")
                        description: qsTr("Only for a wired local network.")
                        on: StreamingPreferences.unlockBitrate
                        onChanged: function(on) {
                            StreamingPreferences.unlockBitrate = on
                            if (StreamingPreferences.autoAdjustBitrate) {
                                slider.applyPreset()
                            }
                            else {
                                StreamingPreferences.bitrateKbps = Math.min(StreamingPreferences.bitrateKbps, slider.to)
                                slider.value = StreamingPreferences.bitrateKbps
                            }
                        }
                    }
                }

                SettingsGroup {
                    heading: qsTr("Network")

                    SettingToggle {
                        title: qsTr("Find computers on the local network")
                        on: StreamingPreferences.enableMdns
                        onChanged: function(on) {
                            StreamingPreferences.enableMdns = on

                            // Restart polling so the mDNS change takes effect
                            if (window.pollingActive) {
                                ComputerManager.stopPollingAsync()
                                ComputerManager.startPolling()
                            }
                        }
                    }

                    SettingToggle {
                        title: qsTr("Check whether the connection is blocked")
                        description: qsTr("If connecting fails, BoxoLight checks whether the network or the provider blocks the ports it needs, and says so.")
                        pref: "detectNetworkBlocking"
                    }
                }

                SettingsGroup {
                    heading: qsTr("Games")

                    SettingToggle {
                        title: qsTr("Let the other computer adjust game settings")
                        description: qsTr("Works only with Nvidia GeForce Experience.")
                        pref: "gameOptimizations"
                    }

                    SettingToggle {
                        title: qsTr("Close the game on the other computer after the session")
                        description: qsTr("Unsaved progress in the game will be lost.")
                        pref: "quitAppAfter"
                    }
                }
            }

            // ================= Security =================
            SecurityView {
                id: securityView
                visible: settingsPage.hostSide && settingsPage.section === 6
                width: parent.width
            }
        }
    }
}
