import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Controls.Material

import ComputerManager 1.0
import QuickConnect 1.0
import BoxoUpdater 1.0

// BoxoLight: the only screen there is before the stream.
// New connection on top, favorite and recent hosts below.
Item {
    id: connectView
    objectName: qsTr("Connection")

    // The host types the number of the engine's pairing in by itself after it
    // let us in, so that pairing is nothing but a moment of waiting
    readonly property bool silentPairing: quickConnect.state === QuickConnect.Pairing && quickConnect.silentPairing
    readonly property bool busy: quickConnect.state === QuickConnect.Connecting ||
                                 quickConnect.state === QuickConnect.Starting || silentPairing
    readonly property bool authorizing: quickConnect.state === QuickConnect.Authorizing
    // Only with a host that has no BoxoLight 1.2: the code is shown here
    readonly property bool codeShown: quickConnect.state === QuickConnect.Pairing && !quickConnect.silentPairing
    readonly property bool pairing: codeShown || authorizing

    // Set when the address was passed on the command line
    property bool autoConnectPending: initialAddress.length > 0

    // In the main window a connection opens in a window of its own (another
    // process) and this one stays free. That other window is us too, with
    // sessionMode set: no lists, just the progress, the code and the stream.
    readonly property bool sessionMode: shell.sessionMode
    property bool sessionStreaming: false

    // Hosts shown on the current tab: favorites or everything, most recent first
    readonly property var shownHosts: {
        var all = quickConnect.hosts
        if (hostTabs.currentIndex !== 0) {
            return all
        }
        var favorites = []
        for (var i = 0; i < all.length; i++) {
            if (all[i].favorite) {
                favorites.push(all[i])
            }
        }
        return favorites
    }

    function startConnection(address) {
        if (connectView.busy || connectView.pairing) {
            return
        }
        if (address !== undefined) {
            addressField.text = address
        }
        if (addressField.text.trim().length === 0) {
            return
        }
        // The main window finds the computer and, the first time, shows the
        // code. The desktop itself then opens in a window of its own.
        quickConnect.connectTo(ComputerManager, addressField.text)
    }

    Connections {
        target: shell

        // Main window: the window of a connection tells how it is doing, and
        // is told whether it is still waited for
        function onSessionNotice(id, what, text) {
            shell.answerNotice(quickConnect.sessionNotice(id, what, text))
        }

        // Window of a connection: Cancel was pressed in the main window.
        // Once the desktop is opening it is too late for that.
        function onStopRequested() {
            if (connectView.sessionMode && !connectView.sessionStreaming && !window.visible) {
                sessionStartTimer.stop()
                connectView.autoConnectPending = false
                quickConnect.cancel()
                window.sessionOver()
            }
        }
    }

    // The other windows add hosts to the lists; and who is online changes
    Timer {
        interval: 8000
        running: !connectView.sessionMode && window.visible
        repeat: true
        triggeredOnStart: true
        onTriggered: quickConnect.refreshHosts()
    }

    Timer {
        id: sessionStartTimer
        interval: 1500
        onTriggered: connectView.startConnection(initialAddress)
    }

    // "Cancel" in a connection window closes it
    Timer {
        id: sessionIdleTimer
        interval: 300
        onTriggered: {
            if (quickConnect.state === QuickConnect.Idle && !connectView.sessionStreaming) {
                window.sessionOver()
            }
        }
    }

    function hasFavorites() {
        var all = quickConnect.hosts
        for (var i = 0; i < all.length; i++) {
            if (all[i].favorite) {
                return true
            }
        }
        return false
    }

    Component.onCompleted: {
        // Open on the favorites unless there are none yet
        hostTabs.currentIndex = hasFavorites() ? 0 : 1
    }

    StackView.onActivated: {
        toolBar.visible = true
        addressField.forceActiveFocus()

        if (sessionMode && sessionStreaming) {
            // Back from the stream: this window has done its job
            window.sessionOver()
            return
        }

        if (autoConnectPending) {
            autoConnectPending = false
            if (sessionMode && sessionDelay > 0) {
                sessionStartTimer.interval = sessionDelay
                sessionStartTimer.start()
            }
            else {
                startConnection(initialAddress)
            }
        }
    }

    QuickConnect {
        id: quickConnect

        onStateChanged: {
            if (connectView.sessionMode && state === QuickConnect.Idle) {
                sessionIdleTimer.restart()
            }
            if (connectView.sessionMode && !window.visible && state === QuickConnect.Failed) {
                // The main window, which is showing the progress, shows the
                // error too, and this window goes away unseen. If nobody is
                // there to take it, it comes out and tells it itself.
                if (shell.notifyMain("failed", quickConnect.errorText)) {
                    window.sessionOver()
                    return
                }
                window.show()
                window.raise()
            }
            else if (connectView.sessionMode && !window.visible &&
                    (state === QuickConnect.Authorizing ||
                     (state === QuickConnect.Pairing && !quickConnect.silentPairing))) {
                // Something to ask, and no main window to ask it (the main
                // window does the asking otherwise, see QuickConnect::handBack)
                window.show()
                window.raise()
            }
        }

        // Main window: the window of a connection has left an error here
        // while this one was in the tray or on another page
        onAttentionNeeded: {
            window.showPage("connect")
            window.bringForward()
        }

        onSessionCreated: function(appName, session, isResume) {
            connectView.sessionStreaming = true
            session.connectionStarted.connect(function() { shell.notifyMain("started") })
            var component = Qt.createComponent("StreamSegue.qml")
            stackView.push(component, {
                "appName": appName,
                "session": session,
                "isResume": isResume
            })
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        anchors.topMargin: 22
        anchors.bottomMargin: 18
        spacing: 16

        // --- A newer version ---
        Rectangle {
            Layout.fillWidth: true
            visible: !connectView.sessionMode &&
                     (updater.latestVersion.length > 0 || updater.state === BoxoUpdater.Installing)
            implicitHeight: 64
            radius: 16
            color: "#12283A"
            border.width: 1
            border.color: "#2C5278"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 14
                spacing: 14

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        font.pointSize: 11
                        font.bold: true
                        text: {
                            switch (updater.state) {
                            case BoxoUpdater.Downloading:
                                return qsTr("Downloading the update… %1%").arg(Math.round(updater.progress * 100))
                            case BoxoUpdater.Installing:
                                return qsTr("Installing the update…")
                            case BoxoUpdater.Failed:
                                return qsTr("The update is not installed")
                            default:
                                return qsTr("A new version is available: %1").arg(updater.latestVersion)
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        opacity: 0.65
                        font.pointSize: 9
                        color: updater.state === BoxoUpdater.Failed ? "#FF8A8A" : Material.foreground
                        text: {
                            switch (updater.state) {
                            case BoxoUpdater.Downloading:
                                return qsTr("BoxoLight restarts by itself.")
                            case BoxoUpdater.Installing:
                                return qsTr("The system may ask for the administrator password. BoxoLight restarts by itself.")
                            case BoxoUpdater.Failed:
                                return updater.errorText
                            default:
                                return qsTr("You have %1. The update downloads and installs itself.").arg(updater.currentVersion)
                            }
                        }
                    }
                }

                BoxoButton {
                    implicitHeight: 40
                    visible: updater.state === BoxoUpdater.Available || updater.state === BoxoUpdater.Failed
                    text: updater.state === BoxoUpdater.Failed ? qsTr("Try again") : qsTr("Update")
                    onClicked: updater.install()
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.leftMargin: 16
                anchors.bottomMargin: 6
                visible: updater.state === BoxoUpdater.Downloading
                width: (parent.width - 32) * updater.progress
                height: 3
                radius: 1.5
                color: "#4FA3E3"
            }
        }

        // --- New connection ---
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: heroColumn.implicitHeight + 52
            radius: 20
            border.width: 1
            border.color: "#24405E"
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: "#16304D" }
                GradientStop { position: 1.0; color: "#101D2D" }
            }

            ColumnLayout {
                id: heroColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 28
                anchors.rightMargin: 28
                spacing: 6

                Label {
                    text: connectView.sessionMode ? qsTr("Connection") : qsTr("Connect to a computer")
                    font.pointSize: 19
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 10
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    visible: !connectView.sessionMode
                    text: qsTr("Type the address shown in BoxoLight on the other computer — in the section This computer.")
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12

                    TextField {
                        id: addressField
                        Layout.fillWidth: true
                        Layout.preferredHeight: 54
                        font.pointSize: 16
                        leftPadding: 18
                        rightPadding: 18
                        topPadding: 0
                        bottomPadding: 0
                        verticalAlignment: TextInput.AlignVCenter
                        text: quickConnect.lastAddress
                        selectByMouse: true
                        enabled: !connectView.busy && !connectView.pairing && !connectView.sessionMode
                        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText

                        background: Rectangle {
                            radius: 14
                            color: "#0B121C"
                            border.width: addressField.activeFocus ? 2 : 1
                            border.color: addressField.activeFocus ? "#4FA3E3" : "#27405C"
                            Behavior on border.color { ColorAnimation { duration: 120 } }
                        }

                        Component.onCompleted: selectAll()

                        Label {
                            anchors.fill: parent
                            anchors.leftMargin: 18
                            verticalAlignment: Text.AlignVCenter
                            visible: addressField.text.length === 0
                            text: qsTr("IP address, for example 192.168.1.20")
                            font: addressField.font
                            color: "#5E7388"
                            elide: Text.ElideRight
                        }

                        Keys.onReturnPressed: connectView.startConnection()
                        Keys.onEnterPressed: connectView.startConnection()
                    }

                    BoxoButton {
                        Layout.preferredHeight: 54
                        Layout.preferredWidth: 190
                        font.pointSize: 12
                        visible: !connectView.busy
                        enabled: !connectView.busy && !connectView.pairing && addressField.text.trim().length > 0
                        text: connectView.sessionMode ? qsTr("Try again") : qsTr("Connect")
                        onClicked: connectView.startConnection()
                    }

                    BoxoButton {
                        Layout.preferredHeight: 54
                        Layout.preferredWidth: 190
                        font.pointSize: 12
                        primary: false
                        // Whenever there is nothing to do but wait: looking
                        // for the computer, the pairing it does by itself,
                        // the desktop opening
                        visible: connectView.busy
                        // Greyed once the window of the connection has begun
                        // to open the desktop: that cannot be stopped from here
                        enabled: quickConnect.cancellable
                        text: qsTr("Cancel")
                        onClicked: quickConnect.cancel()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    // Taller when an error takes more than a line: the card
                    // grows with it
                    Layout.minimumHeight: 26
                    spacing: 10
                    opacity: quickConnect.state !== QuickConnect.Idle ? 1.0 : 0.0
                    Behavior on opacity { NumberAnimation { duration: 150 } }

                    BusyIndicator {
                        Layout.preferredHeight: 26
                        Layout.preferredWidth: 26
                        visible: connectView.busy || connectView.pairing
                        running: visible
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        // An error that the window of a connection has left
                        // here comes with its advice (which ports to check),
                        // and that window is gone: it has to fit
                        maximumLineCount: quickConnect.state === QuickConnect.Failed ? 8 : 3
                        elide: Text.ElideRight
                        font.pointSize: 10
                        // An error may quote what the other computer said
                        textFormat: Text.PlainText
                        color: quickConnect.state === QuickConnect.Failed ? "#FF8A8A" : Material.foreground
                        text: {
                            switch (quickConnect.state) {
                            case QuickConnect.Connecting:
                                return qsTr("Connecting to %1…").arg(quickConnect.hostName)
                            case QuickConnect.Starting:
                                return qsTr("Starting the desktop…")
                            case QuickConnect.Pairing:
                                return quickConnect.silentPairing
                                        ? qsTr("The connection is allowed, opening the desktop…")
                                        : qsTr("Waiting for confirmation on the computer “%1”…").arg(quickConnect.hostName)
                            case QuickConnect.Authorizing:
                                return quickConnect.authWait
                                        ? qsTr("Waiting for an answer on the computer “%1”…").arg(quickConnect.hostName)
                                        : qsTr("The computer “%1” asks to confirm the sign-in").arg(quickConnect.hostName)
                            case QuickConnect.Failed:
                                return quickConnect.errorText
                            default:
                                return ""
                            }
                        }
                    }
                }
            }
        }

        // --- Asking the host to let us in (shown instead of the host lists) ---
        BoxoCard {
            id: authCard
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: connectView.authorizing
            implicitHeight: 300

            readonly property var kinds: quickConnect.authKinds
            property string kind: ""

            function pickKind() {
                if (kinds.indexOf(kind) < 0) {
                    kind = kinds.length > 0 ? kinds[0] : ""
                }
            }

            function reset() {
                codeInput.clear()
                totpInput.clear()
                passwordInput.text = ""
            }

            function focusInput() {
                if (!visible) {
                    return
                }
                if (kind === "code") {
                    codeInput.forceActiveFocus()
                }
                else if (kind === "totp") {
                    totpInput.forceActiveFocus()
                }
                else if (kind === "password") {
                    passwordInput.forceActiveFocus()
                }
            }

            onKindsChanged: pickKind()
            onKindChanged: focusInput()
            onVisibleChanged: {
                reset()
                pickKind()
                focusInput()
            }

            Connections {
                target: quickConnect
                function onStateChanged() {
                    if (quickConnect.authError.length > 0) {
                        authCard.reset()
                        authCard.focusInput()
                    }
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width, 500)
                spacing: 10

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font.pointSize: 13
                    font.bold: true
                    text: quickConnect.authWait ? qsTr("Waiting for confirmation") : qsTr("Confirm the sign-in")
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    opacity: 0.7
                    font.pointSize: 10
                    text: {
                        var host = quickConnect.hostName
                        if (!quickConnect.authWait) {
                            return qsTr("The computer “%1” lets this device in only after a check.").arg(host)
                        }
                        if (authCard.kinds.indexOf("code") >= 0) {
                            return qsTr("A request window has appeared on the computer “%1”. They can press Confirm there — or tell you the code from that window, for you to type it here.").arg(host)
                        }
                        return qsTr("A request window has appeared on the computer “%1”. As soon as Confirm is pressed there, the desktop opens.").arg(host)
                    }
                }

                // What can be typed, when there is more than one thing
                Row {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 4
                    spacing: 6
                    visible: authCard.kinds.length > 1

                    Repeater {
                        model: authCard.kinds

                        TabChip {
                            text: modelData === "code" ? qsTr("Code from the screen")
                                : modelData === "password" ? qsTr("Password") : qsTr("Code from the app")
                            selected: authCard.kind === modelData
                            onClicked: authCard.kind = modelData
                        }
                    }
                }

                PinInput {
                    id: codeInput
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    visible: authCard.kind === "code"
                    length: 6
                    boxWidth: 46
                    onTextChanged: {
                        if (complete) {
                            quickConnect.submitAuth("code", text)
                        }
                    }
                }

                PinInput {
                    id: totpInput
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    visible: authCard.kind === "totp"
                    length: 6
                    boxWidth: 46
                    onTextChanged: {
                        if (complete) {
                            quickConnect.submitAuth("totp", text)
                        }
                    }
                }

                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    visible: authCard.kind === "password"
                    spacing: 8

                    TextField {
                        id: passwordInput
                        Layout.preferredWidth: 280
                        echoMode: TextInput.Password
                        placeholderText: qsTr("Password of the other computer")
                        selectByMouse: true
                        onAccepted: quickConnect.submitAuth("password", text)
                    }

                    BoxoButton {
                        text: qsTr("Sign in")
                        enabled: passwordInput.text.length > 0
                        onClicked: quickConnect.submitAuth("password", passwordInput.text)
                    }
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font.pointSize: 10
                    visible: text.length > 0
                    color: quickConnect.authError.length > 0 ? "#FF8A8A" : Material.foreground
                    opacity: quickConnect.authError.length > 0 ? 1.0 : 0.6
                    text: {
                        if (quickConnect.authError.length > 0) {
                            return quickConnect.authError
                        }
                        if (authCard.kind === "totp") {
                            return qsTr("Six digits from the authenticator app linked to the other computer.")
                        }
                        if (authCard.kind === "code") {
                            return qsTr("The code is new every time and works for two minutes.")
                        }
                        return ""
                    }
                }

                BoxoButton {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    primary: false
                    text: qsTr("Cancel")
                    onClicked: quickConnect.cancel()
                }
            }
        }

        // --- The old way: a host without BoxoLight 1.2 wants our code typed there ---
        BoxoCard {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: connectView.codeShown
            implicitHeight: 260

            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width, 480)
                spacing: 10

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font.pointSize: 13
                    font.bold: true
                    text: qsTr("Connection code")
                }

                Row {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 6
                    Layout.bottomMargin: 6
                    spacing: 10

                    Repeater {
                        model: quickConnect.pin.split("")

                        Rectangle {
                            width: 58
                            height: 72
                            radius: 14
                            color: "#0B121C"
                            border.width: 1
                            border.color: "#27405C"

                            Label {
                                anchors.centerIn: parent
                                text: modelData
                                font.pointSize: 30
                                font.bold: true
                                color: "#4FA3E3"
                            }
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    opacity: 0.7
                    font.pointSize: 10
                    text: qsTr("The computer “%1” has an old version of BoxoLight or another program. Type this code there, in the connection request — the desktop opens right away.").arg(quickConnect.hostName)
                }

                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 8
                    spacing: 10

                    BoxoButton {
                        primary: false
                        text: qsTr("Cancel")
                        onClicked: quickConnect.cancel()
                    }
                }
            }
        }

        // Fills the window of a connection, which has no lists
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: connectView.sessionMode && !connectView.pairing
        }

        // --- Favorites / recent ---
        Row {
            id: hostTabs
            visible: !connectView.pairing && !connectView.sessionMode
            spacing: 6

            property int currentIndex: 1

            Repeater {
                model: [qsTr("Favorites"), qsTr("Recent")]

                AbstractButton {
                    id: tab
                    text: modelData
                    hoverEnabled: true
                    implicitHeight: 36
                    implicitWidth: tabLabel.implicitWidth + 32
                    onClicked: hostTabs.currentIndex = index

                    background: Rectangle {
                        radius: 18
                        color: hostTabs.currentIndex === index ? "#17304A" : (tab.hovered ? "#101C2B" : "transparent")
                        Behavior on color { ColorAnimation { duration: 120 } }
                        border.width: 1
                        border.color: hostTabs.currentIndex === index ? "#2C5278" : "transparent"
                    }

                    contentItem: Label {
                        id: tabLabel
                        text: tab.text
                        font.pointSize: 10
                        font.bold: hostTabs.currentIndex === index
                        opacity: hostTabs.currentIndex === index ? 1.0 : 0.6
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !connectView.pairing && !connectView.sessionMode

            Label {
                anchors.centerIn: parent
                width: Math.min(parent.width, 420)
                visible: connectView.shownHosts.length === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                opacity: 0.45
                font.pointSize: 11
                text: hostTabs.currentIndex === 0 ?
                          qsTr("Computers marked with a star on the Recent tab will be here.") :
                          qsTr("Computers you have connected to will appear here.")
            }

            GridView {
                id: hostGrid
                anchors.fill: parent
                anchors.leftMargin: -6
                anchors.rightMargin: -6
                clip: true
                cellWidth: Math.floor(width / Math.max(1, Math.floor(width / 250)))
                cellHeight: 96
                model: connectView.shownHosts
                boundsBehavior: Flickable.StopAtBounds

                ScrollBar.vertical: ScrollBar {}

                delegate: Item {
                    width: hostGrid.cellWidth
                    height: hostGrid.cellHeight

                    Rectangle {
                        id: tile
                        anchors.fill: parent
                        anchors.margins: 6
                        radius: 16
                        color: tileArea.containsMouse ? "#17283B" : "#121E2D"
                        border.width: 1
                        border.color: tileArea.containsMouse ? "#4FA3E3" : "#1D2C40"
                        opacity: connectView.busy || connectView.pairing ? 0.5 : 1.0
                        scale: tileArea.pressed ? 0.98 : 1.0
                        Behavior on color { ColorAnimation { duration: 120 } }
                        Behavior on border.color { ColorAnimation { duration: 120 } }
                        Behavior on opacity { NumberAnimation { duration: 150 } }
                        Behavior on scale { NumberAnimation { duration: 90 } }

                        MouseArea {
                            id: tileArea
                            anchors.fill: parent
                            hoverEnabled: true
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            cursorShape: Qt.PointingHandCursor

                            onClicked: function(mouse) {
                                if (mouse.button === Qt.RightButton) {
                                    tileMenu.popup()
                                }
                                else {
                                    connectView.startConnection(modelData.address)
                                }
                            }
                        }

                        Rectangle {
                            id: tileIcon
                            anchors.left: parent.left
                            anchors.leftMargin: 14
                            anchors.verticalCenter: parent.verticalCenter
                            width: 46
                            height: 46
                            radius: 13
                            color: "#17304A"

                            Image {
                                anchors.centerIn: parent
                                width: 26
                                height: 26
                                sourceSize.width: 52
                                sourceSize.height: 52
                                source: "qrc:/res/desktop_windows-48px.svg"
                            }
                        }

                        Column {
                            anchors.left: tileIcon.right
                            anchors.leftMargin: 12
                            anchors.right: starButton.left
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2

                            Label {
                                width: parent.width
                                elide: Text.ElideRight
                                font.pointSize: 12
                                font.bold: true
                                text: modelData.title
                            }

                            Row {
                                width: parent.width
                                spacing: 6

                                Rectangle {
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 8
                                    height: 8
                                    radius: 4
                                    color: modelData.online === 1 ? "#3DDC97" : (modelData.online === 2 ? "#5E7388" : "transparent")
                                    border.width: modelData.online === 0 ? 1 : 0
                                    border.color: "#5E7388"
                                }

                                Label {
                                    width: parent.width - 14
                                    elide: Text.ElideRight
                                    opacity: 0.55
                                    font.pointSize: 10
                                    text: modelData.online === 2 ? qsTr("%1 · offline").arg(modelData.address) : modelData.address
                                }
                            }
                        }

                        ToolButton {
                            id: starButton
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            width: 40
                            height: 40
                            font.pointSize: 15
                            text: modelData.favorite ? "\u2605" : "\u2606"
                            Material.foreground: modelData.favorite ? "#FFC857" : Material.foreground
                            opacity: modelData.favorite || tileArea.containsMouse || hovered ? 1.0 : 0.3

                            ToolTip.delay: 800
                            ToolTip.visible: hovered
                            ToolTip.text: modelData.favorite ? qsTr("Remove from favorites") : qsTr("Add to favorites")

                            onClicked: quickConnect.setFavorite(modelData.address, !modelData.favorite)
                        }

                        Menu {
                            id: tileMenu

                            MenuItem {
                                text: qsTr("Connect")
                                onTriggered: connectView.startConnection(modelData.address)
                            }
                            MenuItem {
                                text: modelData.favorite ? qsTr("Remove from favorites") : qsTr("Add to favorites")
                                onTriggered: quickConnect.setFavorite(modelData.address, !modelData.favorite)
                            }
                            MenuItem {
                                text: qsTr("Rename")
                                onTriggered: {
                                    var address = modelData.address
                                    renameDialog.ask(qsTr("Name of the computer"),
                                                     qsTr("Address: %1. An empty field brings back the name the computer gives itself.").arg(address),
                                                     modelData.alias,
                                                     function(text) { quickConnect.renameHost(address, text) })
                                }
                            }
                            MenuItem {
                                text: qsTr("Remove from the list")
                                onTriggered: quickConnect.removeHost(modelData.address)
                            }
                        }
                    }
                }
            }
        }
    }
}
