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
                            case 0: return qsTr("Less traffic and delay: for slow or mobile internet. The picture is simpler.")
                            case 1: return qsTr("The bitrate is chosen for the resolution and the frame rate. Fits most cases.")
                            case 2: return qsTr("The sharpest picture: for a local network and fast internet.")
                            default: return qsTr("You set the bitrate with the slider below — for example, to match the speed of your internet.")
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
                        description: qsTr("It can also be changed during a session, from the remote: the picture is started again in the same window.")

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
                        title: qsTr("Size of the picture")
                        description: {
                            switch (StreamingPreferences.resolutionMode) {
                            case StreamingPreferences.RM_WINDOW:
                                return qsTr("The picture follows the window: resize it, and the other computer sends exactly that many pixels. The sharpest text in a window.")
                            case StreamingPreferences.RM_HOST:
                                return qsTr("The picture is sent in the resolution of the other computer's screen and is scaled to your window.")
                            default:
                                return qsTr("The picture always has the resolution chosen below.")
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
                                     ? qsTr("Setting values too high for your PC or network connection may cause lag, stuttering, or errors.")
                                     : (StreamingPreferences.resolutionMode === StreamingPreferences.RM_HOST
                                        ? qsTr("Used when the other computer does not tell the size of its screen.")
                                        : qsTr("Not used: the size comes from the window."))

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
                                        text: qsTr("Custom resolutions are not officially supported by GeForce Experience, so it will not set your host display resolution. You will need to set it manually while in game.") + "\n\n" +
                                              qsTr("Resolutions that are not supported by your client or host PC may cause streaming errors.") + "\n"
                                        wrapMode: Label.WordWrap
                                        Layout.maximumWidth: 300
                                    }

                                    Label {
                                        text: qsTr("Enter a custom resolution:")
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
                        description: qsTr("More frames are smoother, but need more of the network and of both computers.")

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
                                        text: qsTr("Enter a custom frame rate:")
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
                        title: qsTr("Display mode")
                        description: qsTr("Fullscreen generally provides the best performance, but borderless windowed may work better with features like macOS Spaces, Alt+Tab, screenshot tools, on-screen overlays, etc.")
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
                        description: qsTr("Disabling V-Sync allows sub-frame rendering latency, but it can display visible tearing")
                        pref: "enableVsync"
                    }

                    SettingToggle {
                        title: qsTr("Frame pacing")
                        description: qsTr("Frame pacing reduces micro-stutter by delaying frames that come in too early")
                        enabled: StreamingPreferences.enableVsync
                        on: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
                        onChanged: function(on) { StreamingPreferences.framePacing = on }
                    }

                    SettingToggle {
                        title: qsTr("Enable HDR")
                        description: enabled ? qsTr("The stream will be HDR-capable, but some games may require an HDR monitor on your host PC to enable HDR mode.")
                                             : qsTr("HDR streaming is not supported on this PC.")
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
                        title: qsTr("Audio configuration")
                        description: qsTr("How many speakers the sound of the other computer is sent for.")
                        options: [
                            { text: qsTr("Stereo"), val: StreamingPreferences.AC_STEREO },
                            { text: qsTr("5.1 surround sound"), val: StreamingPreferences.AC_51_SURROUND },
                            { text: qsTr("7.1 surround sound"), val: StreamingPreferences.AC_71_SURROUND }
                        ]
                        value: StreamingPreferences.audioConfig
                        onChosen: function(val) { StreamingPreferences.audioConfig = val }
                    }

                    SettingToggle {
                        title: qsTr("Mute host PC speakers while streaming")
                        description: qsTr("The sound plays only here. It takes effect from the next session.")
                        pref: "playAudioOnHost"
                        inverted: true
                    }

                    SettingToggle {
                        title: qsTr("Mute audio stream when BoxoLight is not the active window")
                        description: qsTr("Mutes BoxoLight's audio when you Alt+Tab out of the stream or click on a different window.")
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
                        title: qsTr("Optimize mouse for remote desktop instead of games")
                        description: qsTr("This enables seamless mouse control without capturing the client's mouse cursor. It is ideal for remote desktop usage but will not work in most games.") + " " +
                                     qsTr("You can toggle this while streaming using Ctrl+Alt+Shift+M.")
                        pref: "absoluteMouseMode"
                    }

                    SettingToggle {
                        title: qsTr("Local cursor over the picture")
                        description: qsTr("The cursor is visible right after connecting, even if the remote computer does not send its own (this is common on Linux). " +
                                          "Turn it off if you see two cursors. During a session it is switched with Ctrl+Alt+Shift+C.")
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
                        title: qsTr("Use touchscreen as a virtual trackpad")
                        description: qsTr("When checked, the touchscreen acts like a trackpad. When unchecked, the touchscreen will directly control the mouse pointer.")
                        pref: "absoluteTouchMode"
                        inverted: true
                    }
                }

                SettingsGroup {
                    heading: qsTr("Keyboard")

                    SettingChoice {
                        title: qsTr("Capture system keyboard shortcuts")
                        description: qsTr("This enables the capture of system-wide keyboard shortcuts like Alt+Tab that would normally be handled by the client OS while streaming.") + " " +
                                     qsTr("NOTE: Certain keyboard shortcuts like Ctrl+Alt+Del on Windows cannot be intercepted by any application, including BoxoLight.")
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
                        description: qsTr("This switches gamepads into a Nintendo-style button layout")
                        pref: "swapFaceButtons"
                    }

                    SettingToggle {
                        title: qsTr("Force gamepad #1 always connected")
                        description: qsTr("Forces a single gamepad to always stay connected to the host, even if no gamepads are actually connected to this PC.") + " " +
                                     qsTr("Only enable this option when streaming a game that doesn't support gamepads being connected after startup.")
                        pref: "multiController"
                        inverted: true
                    }

                    SettingToggle {
                        title: qsTr("Enable mouse control with gamepads by holding the 'Start' button")
                        pref: "gamepadMouse"
                    }

                    SettingToggle {
                        title: qsTr("Process gamepad input when BoxoLight is in the background")
                        description: qsTr("Allows BoxoLight to capture gamepad inputs even if it's not the current window in focus")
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
                        title: qsTr("The remote over the picture")
                        description: qsTr("The button with the logo can be dragged and pinned. A click opens the menu: full screen, monitor, keys, disconnecting. Hide and bring back: Ctrl+Alt+Shift+B.")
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
                        title: qsTr("Opacity at rest")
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
                        title: qsTr("Show performance stats while streaming")
                        description: qsTr("Display real-time stream performance information while streaming.") + " " +
                                     qsTr("You can toggle it at any time while streaming using Ctrl+Alt+Shift+S or Select+L1+R1+X.")
                        pref: "showPerformanceOverlay"
                    }

                    SettingToggle {
                        title: qsTr("Show connection quality warnings")
                        pref: "connectionWarnings"
                    }

                    SettingToggle {
                        title: qsTr("Show configuration warnings")
                        pref: "configurationWarnings"
                    }
                }

                SettingsGroup {
                    heading: qsTr("Between the computers")

                    SettingToggle {
                        title: qsTr("Shared clipboard and files")
                        description: qsTr("Copy on one computer — paste on the other. Files start to transfer at the moment of pasting. " +
                                          "Works when BoxoLight runs on the remote computer too (This computer is turned on).")
                        pref: "clipboardSync"
                    }

                    SettingToggle {
                        title: qsTr("Keep the display awake while streaming")
                        description: qsTr("Prevents the screensaver from starting or the display from going to sleep while streaming.")
                        pref: "keepAwake"
                    }

                    SettingToggle {
                        title: qsTr("Discord Rich Presence integration")
                        description: qsTr("Updates your Discord status to display the name of the game you're streaming.")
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
                    heading: qsTr("You")

                    SettingRow {
                        title: qsTr("Your name")
                        description: qsTr("This is how you are signed in the connection request on the other computer. " +
                                          "If left empty, the user name of the system is used.")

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
                        description: qsTr("A language is one file. How to add yours is described on the project page.")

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
                        title: qsTr("GUI display mode")
                        description: qsTr("How the window of the program opens.")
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
                        description: qsTr("In the tray the program keeps accepting connections to this computer.")
                        options: [
                            { text: qsTr("ask"), val: "ask" },
                            { text: qsTr("minimize to the tray"), val: "tray" },
                            { text: qsTr("close completely"), val: "quit" }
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
                        description: qsTr("Hardware decoding is faster and spares the processor.")
                        options: [
                            { text: qsTr("Automatic (Recommended)"), val: StreamingPreferences.VDS_AUTO },
                            { text: qsTr("Force software decoding"), val: StreamingPreferences.VDS_FORCE_SOFTWARE },
                            { text: qsTr("Force hardware decoding"), val: StreamingPreferences.VDS_FORCE_HARDWARE }
                        ]
                        value: StreamingPreferences.videoDecoderSelection
                        onChosen: function(val) { StreamingPreferences.videoDecoderSelection = val }
                    }

                    SettingChoice {
                        title: qsTr("Video codec")
                        description: qsTr("Newer codecs give a better picture at the same bitrate, if both computers can handle them.")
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
                        title: qsTr("Enable YUV 4:4:4")
                        description: qsTr("Good for streaming desktop and text-heavy games, but not recommended for fast-paced games.")
                        on: StreamingPreferences.enableYUV444
                        onChanged: function(on) {
                            StreamingPreferences.enableYUV444 = on
                            slider.applyPreset()
                        }
                    }

                    SettingToggle {
                        title: qsTr("Unlock bitrate limit (Experimental)")
                        description: qsTr("This unlocks extremely high video bitrates for use with Sunshine hosts. It should only be used when streaming over an Ethernet LAN connection.")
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
                        title: qsTr("Automatically find PCs on the local network (Recommended)")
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
                        title: qsTr("Automatically detect blocked connections (Recommended)")
                        pref: "detectNetworkBlocking"
                    }
                }

                SettingsGroup {
                    heading: qsTr("Games")

                    SettingToggle {
                        title: qsTr("Optimize game settings for streaming")
                        pref: "gameOptimizations"
                    }

                    SettingToggle {
                        title: qsTr("Quit app on host PC after ending stream")
                        description: qsTr("This will close the app or game you are streaming when you end your stream. You will lose any unsaved progress!")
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
