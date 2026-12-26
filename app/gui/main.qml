import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2
import QtQuick.Controls.Material 2.2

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
    color: "#0B121C"
    Material.background: "#0B121C"

    // This function runs prior to creation of the initial StackView item
    function doEarlyInit() {
        // Override the background color to Material 2 colors for Qt 6.5+
        // in order to improve contrast between GFE's placeholder box art
        // and the background of the app grid.
        SdlGamepadKeyNavigation.enable()
    }

    Component.onCompleted: {
        // Show the window according to the user's preferences
        if (SystemProperties.hasDesktopEnvironment) {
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
    }

    // This configures the maximum width of the singleton attached QML ToolTip. If left unconstrained,
    // it will never insert a line break and just extend on forever.
    ToolTip.toolTip.contentWidth: Math.min(tooltipTextLayoutHelper.width, 400)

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
                text: "Подключение"
                iconSource: "qrc:/res/nav_connect.svg"
                selected: toolBar.page === "connect"
                onClicked: showPage("connect")
            }

            NavButton {
                text: "Этот компьютер"
                iconSource: "qrc:/res/nav_host.svg"
                selected: toolBar.page === "host"
                badge: hostManager.pendingPairings.length > 0
                onClicked: showPage("host")
            }

            NavButton {
                id: settingsButton
                text: "Настройки"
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

            Label {
                anchors.centerIn: parent
                text: "Обновить"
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
        text: "Настройки"
        font.pointSize: 20
        font.bold: true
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
        onTriggered: showPage(initialPage)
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
            window.show()
            window.raise()
            window.requestActivate()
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

    NavigableDialog {
        id: closeDialog
        width: Math.min(window.width - 60, 520)
        padding: 26

        contentItem: ColumnLayout {
            spacing: 14

            Label {
                Layout.fillWidth: true
                text: "Закрыть BoxoLight?"
                font.pointSize: 16
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: hostManager.agentRunning ?
                          "Этот компьютер сейчас принимает подключения. В трее он останется доступным, а окно можно будет открыть снова по значку. Если закрыть полностью, подключиться к нему будет нельзя." :
                          "В трее BoxoLight останется под рукой: окно открывается по значку. Выбор запомнится, изменить его можно в настройках."
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    Layout.fillWidth: true
                    text: "Свернуть в трей"
                    onClicked: {
                        closeDialog.close()
                        shell.closeAction = "tray"
                        doClose("tray")
                    }
                }

                BoxoButton {
                    Layout.fillWidth: true
                    primary: false
                    text: "Закрыть полностью"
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
