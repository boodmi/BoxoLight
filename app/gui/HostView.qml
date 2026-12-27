import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Controls.Material

import HostManager 1.0

// BoxoLight: "how to connect to me". The address to give to the person who
// connects, the place for their PIN, and the devices that have access.
Flickable {
    id: hostView
    objectName: qsTr("This computer")

    readonly property bool running: hostManager.state === HostManager.Running
    readonly property bool wide: width >= 860
    readonly property var request: hostManager.pendingPairings.length > 0 ? hostManager.pendingPairings[0] : null
    readonly property bool canEnterPin: running && (request !== null || hostManager.legacyPin)
    property string pinMessage: ""
    property bool pinOk: false

    contentWidth: width
    contentHeight: column.height + 44
    boundsBehavior: Flickable.StopAtBounds
    clip: true

    ScrollBar.vertical: ScrollBar {}

    function submitPin() {
        if (!canEnterPin || !pinInput.complete) {
            return
        }
        if (request !== null) {
            hostManager.submitPin(request.id, pinInput.text,
                                  request.name.length > 0 && request.name !== "roth" ? request.name : request.address)
        }
        else {
            hostManager.submitPin("", pinInput.text, "BoxoLight")
        }
        pinInput.clear()
    }

    onRequestChanged: {
        if (request !== null) {
            pinInput.clear()
            pinInput.forceActiveFocus()
        }
    }

    StackView.onActivated: {
        toolBar.visible = true
        hostManager.active = true
    }

    StackView.onDeactivating: {
        hostManager.active = false
    }

    Connections {
        target: hostManager

        function onPinResult(ok, message) {
            hostView.pinOk = ok
            hostView.pinMessage = message
            pinMessageTimer.restart()
        }
    }

    Timer {
        id: pinMessageTimer
        interval: 8000
        onTriggered: hostView.pinMessage = ""
    }

    Column {
        id: column
        x: 28
        y: 22
        width: hostView.width - 56
        spacing: 16

        // --- Status ---
        Rectangle {
            width: parent.width
            implicitHeight: statusRow.implicitHeight + 48
            height: implicitHeight
            radius: 20
            border.width: 1
            border.color: hostView.running ? "#1F5A46" : "#24405E"
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: hostView.running ? "#123A30" : "#16304D" }
                GradientStop { position: 1.0; color: "#101D2D" }
            }

            RowLayout {
                id: statusRow
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 26
                anchors.rightMargin: 26
                spacing: 18

                Item {
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: 52
                    implicitHeight: 52

                    Rectangle {
                        id: pulse
                        anchors.centerIn: parent
                        width: 52
                        height: 52
                        radius: 26
                        color: hostView.running ? "#3DDC97" : "#5E7388"
                        opacity: 0.18

                        SequentialAnimation on scale {
                            running: hostView.running || hostManager.state === HostManager.Starting
                            loops: Animation.Infinite
                            NumberAnimation { from: 0.75; to: 1.0; duration: 1100; easing.type: Easing.OutQuad }
                            NumberAnimation { from: 1.0; to: 0.75; duration: 1100; easing.type: Easing.InQuad }
                        }
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 18
                        height: 18
                        radius: 9
                        color: hostView.running ? "#3DDC97" :
                               (hostManager.state === HostManager.Failed ? "#FF6B6B" :
                               (hostManager.state === HostManager.Starting ? "#FFC857" : "#5E7388"))
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pointSize: 17
                        font.bold: true
                        text: {
                            switch (hostManager.state) {
                            case HostManager.Running:
                                return qsTr("You can connect to this computer")
                            case HostManager.Starting:
                                return qsTr("Turning on…")
                            case HostManager.NotInstalled:
                                return qsTr("A part of the program is missing")
                            case HostManager.NeedLogin:
                                return qsTr("A password is needed")
                            case HostManager.Failed:
                                return qsTr("Could not turn on")
                            default:
                                return qsTr("Connections are off")
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        opacity: 0.65
                        font.pointSize: 10
                        text: {
                            switch (hostManager.state) {
                            case HostManager.Running:
                                return hostManager.clipboardActive
                                        ? qsTr("%1 · screen, sound, clipboard and files").arg(hostManager.hostName)
                                        : qsTr("%1 · screen, sound, clipboard and files (the clipboard turns on together with the switch)").arg(hostManager.hostName)
                            case HostManager.Starting:
                                return qsTr("This takes a few seconds.")
                            case HostManager.NotInstalled:
                                return qsTr("The screen streaming service is not found. Reinstall BoxoLight.")
                            case HostManager.NeedLogin:
                                return qsTr("Another screen streaming program is already running on this computer. " +
                                       "BoxoLight will work through it — enter the login and the password of its web panel once.")
                            case HostManager.Failed:
                                return hostManager.errorText
                            default:
                                return qsTr("Turn it on — and this computer can be controlled from another device with BoxoLight.")
                            }
                        }
                    }
                }

                BoxoButton {
                    visible: hostManager.state === HostManager.NotInstalled && hostManager.canInstallSunshine
                    text: qsTr("Fix")
                    onClicked: hostManager.installSunshine()
                }

                Switch {
                    id: hostSwitch
                    visible: hostManager.state !== HostManager.NotInstalled
                    scale: 1.25
                    checked: hostManager.agentRunning || hostManager.state === HostManager.Starting
                    onToggled: {
                        if (checked) {
                            hostManager.start()
                        }
                        else {
                            hostManager.stop()
                        }
                        // Follow the real state again
                        checked = Qt.binding(function() {
                            return hostManager.agentRunning || hostManager.state === HostManager.Starting
                        })
                    }
                }
            }
        }

        // --- Login for a streaming service that runs on its own ---
        BoxoCard {
            width: parent.width
            visible: hostManager.state === HostManager.NeedLogin

            ColumnLayout {
                width: parent.width
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    visible: hostManager.errorText.length > 0
                    wrapMode: Text.Wrap
                    color: "#FF8A8A"
                    font.pointSize: 10
                    text: hostManager.errorText
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12

                    TextField {
                        id: loginUser
                        Layout.fillWidth: true
                        placeholderText: qsTr("Login")
                        selectByMouse: true
                        onAccepted: loginPassword.forceActiveFocus()
                    }

                    TextField {
                        id: loginPassword
                        Layout.fillWidth: true
                        placeholderText: qsTr("Password")
                        echoMode: TextInput.Password
                        selectByMouse: true
                        onAccepted: loginButton.clicked()
                    }

                    BoxoButton {
                        id: loginButton
                        text: qsTr("Sign in")
                        enabled: loginUser.text.trim().length > 0 && loginPassword.text.length > 0
                        onClicked: hostManager.setLogin(loginUser.text, loginPassword.text)
                    }
                }
            }
        }

        // --- The two steps ---
        GridLayout {
            width: parent.width
            visible: hostManager.state !== HostManager.NotInstalled
            columns: hostView.wide ? 2 : 1
            columnSpacing: 16
            rowSpacing: 16

            // Step 1: the address
            BoxoCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                implicitHeight: addressColumn.implicitHeight + 44
                opacity: hostView.running ? 1.0 : 0.6

                ColumnLayout {
                    id: addressColumn
                    width: parent.width
                    spacing: 10

                    RowLayout {
                        spacing: 12

                        Rectangle {
                            width: 30
                            height: 30
                            radius: 15
                            color: "#17304A"

                            Label {
                                anchors.centerIn: parent
                                text: "1"
                                font.pointSize: 11
                                font.bold: true
                                color: "#7FC1F5"
                            }
                        }

                        Label {
                            text: qsTr("Tell your address")
                            font.pointSize: 13
                            font.bold: true
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        opacity: 0.6
                        font.pointSize: 10
                        text: qsTr("It is typed in BoxoLight on the other device, in the section Connection.")
                    }

                    Label {
                        visible: hostManager.addresses.length === 0
                        opacity: 0.6
                        font.pointSize: 11
                        text: qsTr("No network connection.")
                    }

                    Repeater {
                        model: hostManager.addresses

                        Rectangle {
                            id: addressRow
                            property bool copied: false

                            Layout.fillWidth: true
                            implicitHeight: 62
                            radius: 14
                            color: addressArea.containsMouse ? "#101C2B" : "#0B121C"
                            border.width: 1
                            border.color: addressArea.containsMouse ? "#4FA3E3" : "#27405C"

                            MouseArea {
                                id: addressArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    hostManager.copyText(modelData.address)
                                    addressRow.copied = true
                                    copiedTimer.restart()
                                }
                            }

                            Timer {
                                id: copiedTimer
                                interval: 1800
                                onTriggered: addressRow.copied = false
                            }

                            Column {
                                anchors.left: parent.left
                                anchors.leftMargin: 18
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 1

                                Label {
                                    text: modelData.address
                                    font.pointSize: 17
                                    font.bold: true
                                    font.letterSpacing: 1
                                }

                                Label {
                                    text: modelData.kind
                                    font.pointSize: 8
                                    opacity: 0.5
                                }
                            }

                            Row {
                                anchors.right: parent.right
                                anchors.rightMargin: 16
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 6

                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: addressRow.copied ? qsTr("Copied") : qsTr("Copy")
                                    font.pointSize: 9
                                    color: addressRow.copied ? "#3DDC97" : "#7FC1F5"
                                    opacity: addressRow.copied || addressArea.containsMouse ? 1.0 : 0.7
                                }

                                Image {
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 18
                                    height: 18
                                    sourceSize.width: 36
                                    sourceSize.height: 36
                                    source: "qrc:/res/copy.svg"
                                    opacity: addressArea.containsMouse ? 0.9 : 0.5
                                }
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: hostManager.addresses.length > 1
                        wrapMode: Text.Wrap
                        opacity: 0.45
                        font.pointSize: 9
                        text: qsTr("Use the address from the network you share with the one who connects.")
                    }
                }
            }

            // Step 2: say yes
            BoxoCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                visible: !hostManager.external
                implicitHeight: confirmColumn.implicitHeight + 44
                opacity: hostView.running ? 1.0 : 0.6
                border.color: hostManager.sessionActive ? "#3DDC97" : "#1D2C40"

                ColumnLayout {
                    id: confirmColumn
                    width: parent.width
                    spacing: 10

                    RowLayout {
                        spacing: 12

                        Rectangle {
                            width: 30
                            height: 30
                            radius: 15
                            color: "#17304A"

                            Label {
                                anchors.centerIn: parent
                                text: "2"
                                font.pointSize: 11
                                font.bold: true
                                color: "#7FC1F5"
                            }
                        }

                        Label {
                            text: qsTr("Confirm the connection")
                            font.pointSize: 13
                            font.bold: true
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pointSize: 10
                        opacity: 0.6
                        text: qsTr("When somebody connects, a window appears in the top right corner of the screen. " +
                              "Press Confirm in it — or tell the code from the window to the one who connects. " +
                              "Without an answer the request is declined by itself in two minutes.")
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: hostManager.sessionActive
                        implicitHeight: sessionLine.implicitHeight + 24
                        radius: 12
                        color: "#0F2A22"
                        border.width: 1
                        border.color: "#1F5A45"

                        Label {
                            id: sessionLine
                            anchors.verticalCenter: parent.verticalCenter
                            x: 14
                            width: parent.width - 28
                            wrapMode: Text.Wrap
                            font.pointSize: 10
                            color: "#3DDC97"
                            text: hostManager.sessionActive
                                  ? qsTr("Connected now: %1").arg(hostManager.session.name +
                                    (hostManager.session.address ? " · " + hostManager.session.address : ""))
                                  : ""
                        }
                    }

                    BoxoButton {
                        Layout.topMargin: 4
                        primary: false
                        implicitHeight: 38
                        font.pointSize: 10
                        text: qsTr("Trusted devices and passwords")
                        onClicked: {
                            window.settingsSection = 3
                            window.showPage("settings")
                        }
                    }
                }
            }

            // Step 2: the PIN
            BoxoCard {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                visible: hostManager.external
                implicitHeight: pinColumn.implicitHeight + 44
                opacity: hostView.running ? 1.0 : 0.6
                border.color: hostView.request !== null ? "#4FA3E3" : "#1D2C40"
                border.width: hostView.request !== null ? 2 : 1

                ColumnLayout {
                    id: pinColumn
                    width: parent.width
                    spacing: 10

                    RowLayout {
                        spacing: 12

                        Rectangle {
                            width: 30
                            height: 30
                            radius: 15
                            color: hostView.request !== null ? "#4FA3E3" : "#17304A"

                            Label {
                                anchors.centerIn: parent
                                text: "2"
                                font.pointSize: 11
                                font.bold: true
                                color: hostView.request !== null ? "#FFFFFF" : "#7FC1F5"
                            }
                        }

                        Label {
                            text: qsTr("Type the PIN of the connecting device")
                            font.pointSize: 13
                            font.bold: true
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pointSize: 10
                        opacity: hostView.request !== null ? 1.0 : 0.6
                        color: hostView.request !== null ? "#7FC1F5" : Material.foreground
                        text: {
                            if (hostView.request !== null) {
                                return hostManager.pendingPairings.length > 1
                                        ? qsTr("A request from %1 (and %2 more). Type the 4 digits from its screen.").arg(hostView.request.address).arg(hostManager.pendingPairings.length - 1)
                                        : qsTr("A request from %1. Type the 4 digits from its screen.").arg(hostView.request.address)
                            }
                            if (hostManager.legacyPin && hostView.running) {
                                return qsTr("Type the 4 digits the one who connects sees on their screen.")
                            }
                            return qsTr("Needed only at the first connection of a new device. The field turns on when a request comes.")
                        }
                    }

                    PinInput {
                        id: pinInput
                        Layout.topMargin: 4
                        active: hostView.canEnterPin
                        onAccepted: hostView.submitPin()
                    }

                    RowLayout {
                        Layout.topMargin: 6
                        spacing: 10

                        BoxoButton {
                            text: qsTr("Allow")
                            enabled: hostView.canEnterPin && pinInput.complete
                            onClicked: hostView.submitPin()
                        }

                        BoxoButton {
                            primary: false
                            visible: hostView.request !== null
                            text: qsTr("Decline")
                            onClicked: hostManager.rejectPairing(hostView.request.id, hostView.request.address)
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: hostView.pinMessage.length > 0
                        wrapMode: Text.Wrap
                        font.pointSize: 10
                        color: hostView.pinOk ? "#3DDC97" : "#FF8A8A"
                        text: hostView.pinMessage
                    }
                }
            }
        }

        // --- Devices ---
        BoxoCard {
            width: parent.width
            visible: hostView.running && hostManager.external

            ColumnLayout {
                width: parent.width
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Devices with access")
                        font.pointSize: 13
                        font.bold: true
                    }

                    Label {
                        visible: hostManager.clients.length > 0
                        text: hostManager.clients.length
                        font.pointSize: 10
                        opacity: 0.5
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: hostManager.clients.length === 0
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: qsTr("Nobody has connected yet. Devices you have allowed connect without a PIN from then on.")
                }

                Repeater {
                    model: hostManager.clients

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        Rectangle {
                            width: 40
                            height: 40
                            radius: 12
                            color: "#17304A"

                            Image {
                                anchors.centerIn: parent
                                width: 22
                                height: 22
                                sourceSize.width: 44
                                sourceSize.height: 44
                                source: "qrc:/res/desktop_windows-48px.svg"
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font.pointSize: 11
                            text: modelData.title
                        }

                        BoxoButton {
                            primary: false
                            implicitHeight: 36
                            font.pointSize: 10
                            text: qsTr("Rename")
                            onClicked: renameDialog.ask(qsTr("Name of the device"), "",
                                                        modelData.title,
                                                        function(text) { hostManager.renameClient(modelData.uuid, text) })
                        }

                        BoxoButton {
                            primary: false
                            danger: true
                            implicitHeight: 36
                            font.pointSize: 10
                            text: qsTr("Revoke access")
                            onClicked: hostManager.unpair(modelData.uuid)
                        }
                    }
                }
            }
        }

        // --- Extras ---
        BoxoCard {
            width: parent.width
            visible: hostManager.state !== HostManager.NotInstalled

            ColumnLayout {
                width: parent.width
                spacing: 4

                Label {
                    text: qsTr("More")
                    font.pointSize: 13
                    font.bold: true
                }

                CheckBox {
                    Layout.fillWidth: true
                    text: qsTr("Accept connections right after signing in to the system")
                    font.pointSize: 11
                    checked: hostManager.autostart
                    onToggled: hostManager.autostart = checked
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.5
                    font.pointSize: 9
                    text: qsTr("While the switch is on, the computer is available with the window closed too — the BoxoLight icon stays in the tray. " +
                          "To connect over the internet you need a shared network (a VPN like Tailscale or ZeroTier) or port forwarding on the router.")
                }

                BoxoButton {
                    Layout.topMargin: 8
                    visible: hostView.running
                    primary: false
                    implicitHeight: 38
                    font.pointSize: 10
                    text: qsTr("Advanced streaming settings")
                    onClicked: hostManager.openWebUi()
                }
            }
        }
    }
}
