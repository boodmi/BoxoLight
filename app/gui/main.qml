import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtQuick.Controls.Material

import ComputerManager 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import SdlGamepadKeyNavigation 1.0

ApplicationWindow {
    property bool pollingActive: false

    // Set by SettingsView to force the back operation to pop all
    // pages except the initial view. This is required when doing
    // a retranslate() because AppView breaks for some reason.
    property bool clearOnBack: false

    id: window
    // BoxoLight: a window of one connection, started by the main window.
    // It shows the progress and the code, then the stream, and goes away.
    readonly property bool sessionMode: shell.sessionMode
    property bool sessionQuitPending: false

    function sessionOver() {
        if (streamSegueErrorDialog.visible) {
            sessionQuitPending = true
        }
        else {
            quitting = true
            Qt.quit()
        }
    }

    // BoxoLight: on Linux the desktop draws the frame of the window in its own
    // (often light) colors, so there we draw the title bar ourselves.
    readonly property bool customFrame: customWindowFrame
    readonly property bool framed: customFrame && visibility === Window.Windowed
    // Rounded corners, like the windows of macOS have
    readonly property int cornerRadius: framed ? 12 : 0
    flags: customFrame ? (Qt.Window | Qt.FramelessWindowHint) : Qt.Window

    function toggleMaximized() {
        if (visibility === Window.Maximized) {
            showNormal()
        }
        else {
            showMaximized()
        }
    }

    title: sessionMode && initialAddress.length > 0 ? initialAddress + " — BoxoLight" : "BoxoLight"
    width: sessionMode ? 760 : 1040
    height: sessionMode ? 520 : 700
    minimumWidth: sessionMode ? 620 : 780
    minimumHeight: sessionMode ? 440 : 560
    color: customFrame ? "transparent" : "#0B121C"
    Material.background: "#0B121C"
    background: Rectangle {
        color: "#0B121C"
        radius: window.cornerRadius
    }

    // This function runs prior to creation of the initial StackView item
    function doEarlyInit() {
        // Override the background color to Material 2 colors for Qt 6.5+
        // in order to improve contrast between GFE's placeholder box art
        // and the background of the app grid.
        SdlGamepadKeyNavigation.enable()
    }

    Component.onCompleted: {
        // Show the window according to the user's preferences
        if (sessionMode) {
            // The window of a connection stays out of sight: the main window
            // shows the progress, and then the desktop comes. It appears only
            // if there is something to say (see ConnectView).
            if (uiShotRequested) {
                window.show()
            }
        }
        else if (SystemProperties.hasDesktopEnvironment) {
            if (StreamingPreferences.uiDisplayMode == StreamingPreferences.UI_MAXIMIZED) {
                window.showMaximized()
            }
            else if (StreamingPreferences.uiDisplayMode == StreamingPreferences.UI_FULLSCREEN) {
                window.showFullScreen()
            }
            else {
                window.show()
            }
        } else {
            window.showFullScreen()
        }

        if (isGuiLaunch) {
            // Display any modal dialogs for configuration warnings
            if (StreamingPreferences.configurationWarnings) {
                if (SystemProperties.isWow64) {
                    wow64Dialog.open()
                }

                // Hardware acceleration is checked asynchronously
                SystemProperties.hasHardwareAccelerationChanged.connect(hasHardwareAccelerationChanged)
            }

            // We still need to load the remaining properties even if config warnings are disabled,
            // since some of them are used by the SettingsView to enable/disable certain options.
            SystemProperties.startAsyncLoad()
        }
    }

    function hasHardwareAccelerationChanged() {
        if (!SystemProperties.hasHardwareAcceleration && StreamingPreferences.videoDecoderSelection !== StreamingPreferences.VDS_FORCE_SOFTWARE) {
            noHwDecoderDialog.open()
        }
    }

    function hasUnmappedGamepadsChanged() {
        if (SystemProperties.unmappedGamepads) {
            unmappedGamepadDialog.unmappedGamepads = SystemProperties.unmappedGamepads
            unmappedGamepadDialog.open()
        }
    }

    // It would be better to use TextMetrics here, but it always lays out
    // the text slightly more compactly than real Text does in ToolTip,
    // causing unexpected line breaks to be inserted
    Text {
        id: tooltipTextLayoutHelper
        visible: false
        font: ToolTip.toolTip.font
        text: ToolTip.toolTip.text

        // This configures the maximum width of the singleton attached QML ToolTip. If left unconstrained,
        // it will never insert a line break and just extend on forever.
        ToolTip.toolTip.contentWidth: Math.min(tooltipTextLayoutHelper.width, 400)
    }


    function goBack() {
        if (stackView.busy) {
            return
        }

        if (clearOnBack) {
            // Pop all items except the first one
            stackView.pop(null)
            clearOnBack = false
        }
        else {
            stackView.pop()
        }
    }

    StackView {
        id: stackView
        anchors.left: toolBar.visible ? toolBar.right : parent.left
        anchors.right: parent.right
        anchors.top: pageTitle.visible ? pageTitle.bottom : titleBar.bottom
        anchors.bottom: parent.bottom
        focus: true
        clip: true

        // Pages fade into each other
        pushEnter: Transition {
            ParallelAnimation {
                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 160; easing.type: Easing.OutCubic }
                NumberAnimation { property: "y"; from: 10; to: 0; duration: 160; easing.type: Easing.OutCubic }
            }
        }
        pushExit: Transition {
            NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 90 }
        }
        popEnter: Transition {
            NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 160; easing.type: Easing.OutCubic }
        }
        popExit: Transition {
            NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 90 }
        }

        Component.onCompleted: {
            // Perform our early initialization before constructing
            // the initial view and pushing it to the StackView
            doEarlyInit()
            push(initialView)
            if (initialPage.length > 0) {
                pageTimer.start()
            }
        }

        onCurrentItemChanged: {
            // Ensure focus travels to the next view when going back
            if (currentItem) {
                currentItem.forceActiveFocus()
            }
        }

        Keys.onEscapePressed: {
            if (!toolBar.visible || stackView.busy) {
                return
            }

            if (depth > 1) {
                goBack()
            }
            else {
                quitConfirmationDialog.open()
            }
        }

        Keys.onBackPressed: {
            if (!toolBar.visible || stackView.busy) {
                return
            }

            if (depth > 1) {
                goBack()
            }
            else {
                quitConfirmationDialog.open()
            }
        }

        Keys.onMenuPressed: {
            settingsButton.activate()
        }

        // This is a keypress we've reserved for letting the
        // SdlGamepadKeyNavigation object tell us to show settings
        // when Menu is consumed by a focused control.
        Keys.onHangupPressed: {
            settingsButton.activate()
        }
    }

    // BoxoLight doesn't keep a host list, so nothing is polled in the background.
    // The QuickConnect object polls only while a connection is being set up.
    onVisibleChanged: {
        // Poll for gamepad input only when the window is in focus
        SdlGamepadKeyNavigation.notifyWindowFocus(visible && active)
        if (sessionMode && visible) {
            shell.notifyMain("shown")
        }
    }

    onActiveChanged: {
        // Poll for gamepad input only when the window is in focus
        SdlGamepadKeyNavigation.notifyWindowFocus(visible && active)
    }

    function navigateTo(url, objectType)
    {
        if (stackView.busy) {
            return
        }

        var existingItem = stackView.find(function(item, index) {
            return item instanceof objectType
        })

        if (existingItem !== null) {
            // Pop to the existing item
            stackView.pop(existingItem)
        }
        else {
            // Create a new item
            stackView.push(url)
        }
    }

    // BoxoLight: side menu instead of the toolbar. The id is kept because the
    // stream pages hide it by name.
    Rectangle {
        id: toolBar
        anchors.left: parent.left
        anchors.top: titleBar.bottom
        anchors.bottom: parent.bottom
        width: sessionMode ? 0 : 104
        clip: true
        color: "#080D15"
        bottomLeftRadius: window.cornerRadius

        readonly property string page: stackView.currentItem instanceof SettingsView ? "settings" :
                                       (stackView.currentItem instanceof HostView ? "host" : "connect")

        Rectangle {
            anchors.right: parent.right
            width: 1
            height: parent.height
            color: "#162233"
        }

        Column {
            anchors.top: parent.top
            anchors.topMargin: 16
            width: parent.width
            spacing: 4

            Image {
                anchors.horizontalCenter: parent.horizontalCenter
                height: 44
                width: 44 * sourceSize.width / Math.max(1, sourceSize.height)
                source: "qrc:/res/boxolith.png"
                fillMode: Image.PreserveAspectFit
                smooth: true
                mipmap: true
            }

            Item { width: 1; height: 14 }

            NavButton {
                text: qsTr("Connection")
                iconSource: "qrc:/res/nav_connect.svg"
                selected: toolBar.page === "connect"
                onClicked: showPage("connect")
            }

            NavButton {
                text: qsTr("This computer")
                // The Mac version only connects to other computers
                visible: Qt.platform.os !== "osx"
                iconSource: "qrc:/res/nav_host.svg"
                selected: toolBar.page === "host"
                badge: (hostManager.external && hostManager.pendingPairings.length > 0) || hostManager.sessionActive
                onClicked: showPage("host")
            }

            NavButton {
                id: settingsButton
                text: qsTr("Settings")
                iconSource: "qrc:/res/settings.svg"
                selected: toolBar.page === "settings"
                onClicked: showPage("settings")

                Shortcut {
                    enabled: toolBar.visible
                    sequence: StandardKey.Preferences
                    onActivated: settingsButton.activate()
                }
            }
        }

        Label {
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 12
            anchors.horizontalCenter: parent.horizontalCenter
            text: updater.currentVersion
            font.pointSize: 8
            opacity: 0.35
        }

        // A newer version is out
        Rectangle {
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 34
            anchors.horizontalCenter: parent.horizontalCenter
            visible: updater.latestVersion.length > 0
            width: 84
            height: 30
            radius: 15
            color: updateArea.containsMouse ? "#2A6DA8" : "#1D4E7A"
            Behavior on color { ColorAnimation { duration: 120 } }

            Label {
                anchors.centerIn: parent
                text: qsTr("Update")
                font.pointSize: 9
                font.bold: true
            }

            MouseArea {
                id: updateArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: showPage("connect")
            }
        }
    }

    // Title of the pages that don't draw their own
    Label {
        id: pageTitle
        visible: toolBar.visible && stackView.currentItem instanceof SettingsView
        anchors.left: toolBar.right
        anchors.leftMargin: 28
        anchors.top: titleBar.bottom
        height: visible ? 64 : 0
        verticalAlignment: Text.AlignVCenter
        text: qsTr("Settings")
        font.pointSize: 20
        font.bold: true
    }

    // The sections of the settings
    property int settingsSection: 0

    Row {
        visible: pageTitle.visible
        anchors.left: pageTitle.right
        anchors.leftMargin: 26
        anchors.verticalCenter: pageTitle.verticalCenter
        spacing: 6

        Repeater {
            model: Qt.platform.os === "osx" ? [qsTr("Picture"), qsTr("Sound and input"), qsTr("Program")]
                                            : [qsTr("Picture"), qsTr("Sound and input"), qsTr("Program"), qsTr("Security")]

            TabChip {
                text: modelData
                selected: window.settingsSection === index
                onClicked: window.settingsSection = index
            }
        }
    }

    // --- Our own window frame (Linux) ---
    Rectangle {
        id: titleBar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: window.customFrame ? 38 : 0
        visible: window.customFrame
        color: "#080D15"
        topLeftRadius: window.cornerRadius
        topRightRadius: window.cornerRadius
        z: 50

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton
            onPressed: window.startSystemMove()
            onDoubleClicked: window.toggleMaximized()
        }

        Label {
            anchors.left: parent.left
            anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            text: window.title
            font.pointSize: 9
            opacity: 0.6
        }

        Row {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom

            Repeater {
                model: [
                    { glyph: "\u2013", danger: false, action: "min" },
                    { glyph: "\u25A1", danger: false, action: "max" },
                    { glyph: "\u2715", danger: true, action: "close" }
                ]

                Rectangle {
                    width: 46
                    height: titleBar.height
                    color: frameButtonArea.containsMouse ? (modelData.danger ? "#C0392B" : "#17283B") : "transparent"
                    topRightRadius: modelData.action === "close" ? window.cornerRadius : 0
                    Behavior on color { ColorAnimation { duration: 100 } }

                    Label {
                        anchors.centerIn: parent
                        text: modelData.glyph
                        font.pointSize: modelData.action === "max" ? 11 : 10
                        opacity: frameButtonArea.containsMouse ? 1.0 : 0.7
                    }

                    MouseArea {
                        id: frameButtonArea
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: {
                            if (modelData.action === "min") {
                                window.showMinimized()
                            }
                            else if (modelData.action === "max") {
                                window.toggleMaximized()
                            }
                            else {
                                window.close()
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: "#162233"
        }
    }

    // The outline and the edges to resize the window by
    Rectangle {
        anchors.fill: parent
        visible: window.framed
        color: "transparent"
        radius: window.cornerRadius
        border.width: 1
        border.color: "#27405C"
        z: 60
    }

    Repeater {
        model: window.framed ? [
            { edges: Qt.LeftEdge, cursor: Qt.SizeHorCursor },
            { edges: Qt.RightEdge, cursor: Qt.SizeHorCursor },
            { edges: Qt.TopEdge, cursor: Qt.SizeVerCursor },
            { edges: Qt.BottomEdge, cursor: Qt.SizeVerCursor },
            { edges: Qt.TopEdge | Qt.LeftEdge, cursor: Qt.SizeFDiagCursor },
            { edges: Qt.BottomEdge | Qt.RightEdge, cursor: Qt.SizeFDiagCursor },
            { edges: Qt.TopEdge | Qt.RightEdge, cursor: Qt.SizeBDiagCursor },
            { edges: Qt.BottomEdge | Qt.LeftEdge, cursor: Qt.SizeBDiagCursor }
        ] : []

        MouseArea {
            readonly property int grip: 5
            readonly property bool corner: (modelData.edges & (Qt.LeftEdge | Qt.RightEdge)) && (modelData.edges & (Qt.TopEdge | Qt.BottomEdge))
            z: corner ? 71 : 70
            x: (modelData.edges & Qt.RightEdge) ? window.width - width : 0
            y: (modelData.edges & Qt.BottomEdge) ? window.height - height : 0
            width: (modelData.edges & (Qt.LeftEdge | Qt.RightEdge)) ? (corner ? 12 : grip) : window.width
            height: (modelData.edges & (Qt.TopEdge | Qt.BottomEdge)) ? (corner ? 12 : grip) : window.height
            cursorShape: modelData.cursor
            acceptedButtons: Qt.LeftButton
            onPressed: window.startSystemResize(modelData.edges)
        }
    }

    Timer {
        id: pageTimer
        interval: 600
        // "settings", or "settings:3:400" - the section and how far it is scrolled
        onTriggered: {
            var parts = initialPage.split(":")
            if (parts.length > 1) {
                window.settingsSection = parseInt(parts[1])
            }
            showPage(parts[0])
            if (parts.length > 2) {
                scrollTimer.offset = parseInt(parts[2])
                scrollTimer.start()
            }
        }
    }

    Timer {
        id: scrollTimer
        property int offset: 0
        interval: 900
        onTriggered: stackView.currentItem.contentY = offset
    }

    // BoxoLight: closing the window. Asked once; the answer is kept and can be
    // changed in the settings.
    property bool quitting: false

    function doClose(action) {
        if (action === "tray") {
            if (hostManager.agentRunning || !shell.trayAvailable) {
                // The background process keeps the computer reachable and
                // has the tray icon; the window itself isn't needed.
                quitting = true
                Qt.quit()
            }
            else {
                shell.hideToTray()
                window.hide()
            }
        }
        else {
            if (hostManager.agentRunning) {
                hostManager.stop()
            }
            quitting = true
            Qt.quit()
        }
    }

    onClosing: function(close) {
        if (quitting || shell.quitting || !toolBar.visible || sessionMode) {
            return
        }
        close.accepted = false
        if (shell.closeAction === "ask") {
            closeDialog.open()
        }
        else {
            doClose(shell.closeAction)
        }
    }

    Connections {
        target: shell

        function onShowRequested(address) {
            shell.windowShown()
            if (window.visibility === Window.Minimized) {
                window.showNormal()
            }
            window.show()
            window.raise()
            window.requestActivate()
            // Most likely somebody asks to connect to this computer
            hostManager.refresh()
            if (address.length > 0 && stackView.currentItem && stackView.currentItem.startConnection) {
                stackView.currentItem.startConnection(address)
            }
        }

        function onQuitRequested() {
            quitting = true
            Qt.quit()
        }
    }

    Connections {
        target: updater

        // The new version is installed and is about to start
        function onRestartRequested() {
            quitting = true
            Qt.quit()
        }
    }

    RenameDialog {
        id: renameDialog
    }

    // --- Somebody asks to connect to this computer ---
    // The code shown on the device that asks is what lets it in: nobody gets
    // access by a click alone, however many requests they send.
    function checkRequests() {
        // Only with a Sunshine that somebody else runs here. Ours is asked
        // by the agent, which shows a window of its own in the corner.
        if (sessionMode) {
            return
        }
        var pending = hostManager.external ? hostManager.pendingPairings : []
        if (pending.length === 0) {
            if (requestDialog.visible) {
                requestDialog.close()
            }
            return
        }
        if (requestDialog.visible) {
            var still = false
            for (var i = 0; i < pending.length; i++) {
                still = still || pending[i].id === requestDialog.request.id
            }
            if (!still) {
                requestDialog.close()
            }
            return
        }
        if (requestDialog.postponed.indexOf(pending[0].id) < 0 && !hostManager.legacyPin) {
            requestDialog.request = pending[0]
            requestDialog.message = ""
            requestPin.clear()
            requestDialog.open()
        }
    }

    Connections {
        target: hostManager

        function onPendingChanged() {
            window.checkRequests()
        }

        function onPinResult(ok, message) {
            if (!requestDialog.visible) {
                return
            }
            requestDialog.busy = false
            if (ok) {
                requestDialog.close()
            }
            else {
                requestDialog.message = qsTr("Wrong code. Check it on the screen of that device.")
                requestPin.clear()
                requestPin.forceActiveFocus()
            }
        }
    }

    NavigableDialog {
        id: requestDialog
        width: Math.min(window.width - 60, 480)
        padding: 28
        closePolicy: Popup.CloseOnEscape

        property var request: ({ id: "", name: "", address: "" })
        property var postponed: []
        property string message: ""
        property bool busy: false

        function allow() {
            if (requestPin.complete && !busy) {
                busy = true
                message = ""
                hostManager.submitPin(request.id, requestPin.text, request.name)
            }
        }

        onOpened: requestPin.forceActiveFocus()
        onClosed: {
            busy = false
            // Closed without an answer: it stays on the "This computer" page
            if (postponed.indexOf(request.id) < 0) {
                postponed.push(request.id)
            }
        }

        contentItem: ColumnLayout {
            spacing: 12

            Label {
                Layout.fillWidth: true
                text: qsTr("Connection request")
                font.pointSize: 16
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 11
                textFormat: Text.PlainText
                text: qsTr("“%1” wants to control this computer.").arg((requestDialog.request.name || qsTr("Device")) +
                      (requestDialog.request.address ? " (" + requestDialog.request.address + ")" : ""))
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.65
                font.pointSize: 10
                text: qsTr("To allow, type the 4-digit code shown on the screen of that device. " +
                      "If you do not expect a connection — decline: requests from this address will not be shown for 10 minutes.")
            }

            PinInput {
                id: requestPin
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: 6
                active: !requestDialog.busy
                onAccepted: requestDialog.allow()
            }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                visible: text.length > 0
                color: "#FF8A8A"
                font.pointSize: 10
                text: requestDialog.message
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 8
                spacing: 10

                BoxoButton {
                    Layout.fillWidth: true
                    primary: false
                    danger: true
                    text: qsTr("Decline")
                    onClicked: {
                        hostManager.rejectPairing(requestDialog.request.id, requestDialog.request.address)
                        requestDialog.close()
                    }
                }

                BoxoButton {
                    Layout.fillWidth: true
                    enabled: requestPin.complete && !requestDialog.busy
                    text: qsTr("Allow")
                    onClicked: requestDialog.allow()
                }
            }
        }
    }

    NavigableDialog {
        id: closeDialog
        width: Math.min(window.width - 60, 520)
        padding: 26

        contentItem: ColumnLayout {
            spacing: 14

            Label {
                Layout.fillWidth: true
                text: qsTr("Close BoxoLight?")
                font.pointSize: 16
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: hostManager.agentRunning ?
                          qsTr("This computer accepts connections right now. In the tray it stays available, and the window can be opened again from the icon. If you close it completely, nobody can connect to it.") :
                          qsTr("In the tray BoxoLight stays at hand: the window opens from the icon. The choice is remembered, you can change it in the settings.")
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    Layout.fillWidth: true
                    text: qsTr("Minimize to the tray")
                    onClicked: {
                        closeDialog.close()
                        shell.closeAction = "tray"
                        doClose("tray")
                    }
                }

                BoxoButton {
                    Layout.fillWidth: true
                    primary: false
                    text: qsTr("Close completely")
                    onClicked: {
                        closeDialog.close()
                        shell.closeAction = "quit"
                        doClose("quit")
                    }
                }
            }
        }
    }

    function showPage(page) {
        if (stackView.busy || !toolBar.visible || sessionMode) {
            return
        }
        if (page === toolBar.page && !clearOnBack) {
            return
        }

        // The connection page is always at the bottom of the stack: it owns
        // the connection in progress.
        if (stackView.depth > 1) {
            clearOnBack = false
            stackView.pop(null, page === "connect" ? StackView.PopTransition : StackView.Immediate)
        }
        if (page === "host") {
            stackView.push("qrc:/gui/HostView.qml")
        }
        else if (page === "settings") {
            stackView.push("qrc:/gui/SettingsView.qml")
        }
    }

    ErrorMessageDialog {
        id: noHwDecoderDialog
        text: qsTr("No functioning hardware accelerated video decoder was detected by BoxoLight. " +
                   "Your streaming performance may be severely degraded in this configuration.")
        helpText: qsTr("Click the Help button for more information on solving this problem.")
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Fixing-Hardware-Decoding-Problems"
    }

    NavigableMessageDialog {
        id: wow64Dialog
        standardButtons: Dialog.Ok | Dialog.Cancel
        text: qsTr("This version of BoxoLight isn't optimized for your PC. Please download the '%1' version of BoxoLight for the best streaming performance.").arg(SystemProperties.friendlyNativeArchName)
        onAccepted: {
            Qt.openUrlExternally("https://boxolith.com");
        }
    }

    ErrorMessageDialog {
        id: unmappedGamepadDialog
        property string unmappedGamepads : ""
        text: qsTr("BoxoLight detected gamepads without a mapping:") + "\n" + unmappedGamepads
        helpTextSeparator: "\n\n"
        helpText: qsTr("Click the Help button for information on how to map your gamepads.")
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Gamepad-Mapping"
    }

    // This dialog appears when quitting via keyboard or gamepad button
    NavigableMessageDialog {
        id: quitConfirmationDialog
        standardButtons: Dialog.Yes | Dialog.No
        text: qsTr("Are you sure you want to quit?")
        // For keyboard/gamepad navigation
        onAccepted: Qt.quit()
    }

    // HACK: This belongs in StreamSegue but keeping a dialog around after the parent
    // dies can trigger bugs in Qt 5.12 that cause the app to crash. For now, we will
    // host this dialog in a QML component that is never destroyed.
    //
    // To repro: Start a stream, cut the network connection to trigger the "Connection
    // terminated" dialog, wait until the app grid times out back to the PC grid, then
    // try to dismiss the dialog.
    ErrorMessageDialog {
        id: streamSegueErrorDialog

        property bool quitAfter: false

        onClosed: {
            if (quitAfter || sessionQuitPending) {
                quitting = true
                Qt.quit()
            }

            // StreamSegue assumes its dialog will be re-created each time we
            // start streaming, so fake it by wiping out the text each time.
            text = ""
        }
    }
}
