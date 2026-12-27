import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

import HostManager 1.0

// BoxoLight: who is connected to this computer, whom it trusts and what a
// device has to show before it is let in. A section of the settings.
Item {
    id: security

    readonly property bool locked: hostManager.securityLocked

    implicitHeight: column.height + 28
    height: implicitHeight

    onVisibleChanged: hostManager.active = visible
    Component.onDestruction: hostManager.active = false

    function deviceLine(device) {
        var parts = []
        if (device.user) {
            parts.push(device.user)
        }
        if (device.address) {
            parts.push(device.address)
        }
        if (device.seen) {
            parts.push(qsTr("seen %1").arg(device.seen))
        }
        return parts.join(" · ")
    }

    function failed() {
        notice.text = hostManager.sessionActive
                ? qsTr("This cannot be changed while somebody is connected to the computer.")
                : qsTr("Could not save. Try again.")
        noticeTimer.restart()
    }

    QtObject {
        id: notice
        property string text: ""
    }

    // For the tests: "settings:3:0:totp" opens a dialog for the picture
    Timer {
        interval: 1500
        running: security.visible && initialPage.split(":").length > 3
        onTriggered: {
            var what = initialPage.split(":")[3]
            if (what === "totp") {
                totpDialog.ask("")
            }
            else if (what === "password") {
                passwordDialog.ask("")
            }
            else if (what === "none") {
                noneDialog.ask({ name: "Laptop", fingerprint: "" })
            }
            else if (what === "trust") {
                trustDialog.ask({ name: "Laptop", fingerprint: "" })
            }
        }
    }

    Timer {
        id: noticeTimer
        interval: 6000
        onTriggered: notice.text = ""
    }

    Column {
        id: column
        width: parent.width
        spacing: 16

        // --- Nothing can be changed during a session ---
        Rectangle {
            width: parent.width
            visible: security.locked || notice.text.length > 0
            implicitHeight: noticeLabel.implicitHeight + 28
            radius: 14
            color: "#2A2110"
            border.width: 1
            border.color: "#6B5320"

            Label {
                id: noticeLabel
                x: 16
                width: parent.width - 32
                anchors.verticalCenter: parent.verticalCenter
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#F2C94C"
                text: security.locked
                      ? qsTr("Somebody is connected to this computer right now, and another person may be moving the mouse. " +
                        "So nothing can be changed here until the session ends.")
                      : notice.text
            }
        }

        // --- Who is connected ---
        BoxoCard {
            width: parent.width

            ColumnLayout {
                width: parent.width
                spacing: 8

                Label {
                    text: qsTr("Connected now")
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    visible: !hostManager.sessionActive
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: hostManager.state === HostManager.Running
                          ? qsTr("Nobody is connected to this computer.")
                          : qsTr("The computer does not accept connections right now.")
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: hostManager.sessionActive
                    spacing: 12

                    Rectangle {
                        width: 12
                        height: 12
                        radius: 6
                        color: "#3DDC97"
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font.pointSize: 11
                            font.bold: true
                            text: (hostManager.session.name || "") +
                                  (hostManager.session.trusted ? "  · " + qsTr("trusted") : "")
                        }

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            opacity: 0.6
                            font.pointSize: 10
                            text: {
                                var parts = []
                                if (hostManager.session.user) {
                                    parts.push(hostManager.session.user)
                                }
                                if (hostManager.session.address) {
                                    parts.push(hostManager.session.address)
                                }
                                if (hostManager.session.since) {
                                    parts.push(qsTr("since %1").arg(hostManager.session.since))
                                }
                                return parts.join(" · ")
                            }
                        }
                    }

                    BoxoButton {
                        primary: false
                        danger: true
                        implicitHeight: 36
                        font.pointSize: 10
                        text: qsTr("Disconnect", "someone else")
                        onClicked: hostManager.disconnectSession()
                    }
                }
            }
        }

        // --- For everybody ---
        BoxoCard {
            width: parent.width

            ColumnLayout {
                width: parent.width
                spacing: 10

                Label {
                    text: qsTr("Sign-in for all devices")
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: qsTr("At every connection a request window appears in the corner of the screen: Confirm, Decline and a code " +
                          "that can be told to the one who connects. A permanent password and an authenticator app are " +
                          "two more ways to sign in when nobody is at the computer. They work for all devices.")
                }

                MethodRow {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    title: qsTr("Permanent password")
                    stateText: hostManager.hasPassword ? qsTr("Set") : qsTr("Not set")
                    on: hostManager.hasPassword
                    setText: hostManager.hasPassword ? qsTr("Change") : qsTr("Set up", "password")
                    onSetClicked: passwordDialog.ask("")
                    onClearClicked: {
                        if (!hostManager.clearPassword("")) {
                            security.failed()
                        }
                    }
                }

                MethodRow {
                    Layout.fillWidth: true
                    title: qsTr("Authenticator app (2FA)")
                    stateText: hostManager.hasTotp ? qsTr("Linked", "app") : qsTr("Not linked")
                    on: hostManager.hasTotp
                    setText: hostManager.hasTotp ? qsTr("Set up again") : qsTr("Link")
                    onSetClicked: totpDialog.ask("")
                    onClearClicked: {
                        if (!hostManager.clearTotp("")) {
                            security.failed()
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.45
                    font.pointSize: 9
                    text: qsTr("Hardware keys will come in one of the next versions.")
                }
            }
        }

        // --- The privacy mode ---
        SettingsGroup {
            visible: hostManager.privacySupported
            heading: qsTr("Privacy mode")

            SettingToggle {
                enabled: !security.locked
                title: qsTr("Allow the one who is connected to hide the screen")
                description: qsTr("From the remote they can cover this screen with a picture \"This computer is being controlled through BoxoLight\" " +
                                  "and turn off the local keyboard and mouse, so that nobody near the computer sees or disturbs the work. " +
                                  "It ends with the session. To take the control back at the computer, hold Esc for 5 seconds.")
                on: hostManager.privacyAllowed
                onChanged: function(on) {
                    if (!hostManager.setPrivacyAllowed(on)) {
                        security.failed()
                    }
                }
            }
        }

        // --- Trusted ---
        BoxoCard {
            width: parent.width

            ColumnLayout {
                width: parent.width
                spacing: 10

                Label {
                    text: qsTr("Trusted devices")
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: hostManager.trustedDevices.length === 0
                          ? qsTr("None yet. A trusted device can be given a password or an authenticator of its own, or be let in without asking. You can trust a device from the list below — after it has connected at least once.")
                          : qsTr("The request window appears for them too. Each can be given a password or an authenticator of its own — or be let in without asking.")
                }

                Repeater {
                    model: hostManager.trustedDevices

                    Rectangle {
                        id: deviceBox
                        Layout.fillWidth: true
                        implicitHeight: deviceColumn.implicitHeight + 28
                        radius: 14
                        color: "#0E1826"
                        border.width: 1
                        border.color: "#1D2C40"

                        readonly property var device: modelData

                        ColumnLayout {
                            id: deviceColumn
                            x: 16
                            y: 14
                            width: parent.width - 32
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 12

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2

                                    Label {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        font.pointSize: 11
                                        font.bold: true
                                        text: deviceBox.device.name
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        opacity: 0.6
                                        font.pointSize: 10
                                        visible: text.length > 0
                                        text: security.deviceLine(deviceBox.device)
                                    }
                                }

                                BoxoButton {
                                    primary: false
                                    danger: true
                                    implicitHeight: 34
                                    font.pointSize: 10
                                    enabled: !security.locked
                                    text: qsTr("Stop trusting")
                                    onClicked: {
                                        if (!hostManager.setTrusted(deviceBox.device.fingerprint, false)) {
                                            security.failed()
                                        }
                                    }
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 6

                                Repeater {
                                    model: [
                                        { id: "general", text: qsTr("Common and its own") },
                                        { id: "own", text: qsTr("Only its own") },
                                        { id: "none", text: qsTr("Let in without asking") }
                                    ]

                                    TabChip {
                                        implicitHeight: 32
                                        enabled: !security.locked
                                        text: modelData.text
                                        selected: deviceBox.device.policy === modelData.id
                                        onClicked: {
                                            if (modelData.id === "none" && deviceBox.device.policy !== "none") {
                                                noneDialog.ask(deviceBox.device)
                                            }
                                            else if (!hostManager.setPolicy(deviceBox.device.fingerprint, modelData.id)) {
                                                security.failed()
                                            }
                                        }
                                    }
                                }
                            }

                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                font.pointSize: 10
                                readonly property bool ownSet: deviceBox.device.hasPassword || deviceBox.device.hasTotp
                                readonly property bool generalSet: hostManager.hasPassword || hostManager.hasTotp
                                readonly property bool stuck: deviceBox.device.policy === "own" && !ownSet
                                color: deviceBox.device.policy === "none" ? "#F2C94C" : Material.foreground
                                opacity: deviceBox.device.policy === "none" ? 1.0 : 0.6
                                text: {
                                    if (deviceBox.device.policy === "none") {
                                        return qsTr("Connects right away: no password, no code, no confirmation. A window will only tell you about it and offer Disconnect.")
                                    }
                                    if (deviceBox.device.policy === "own") {
                                        return ownSet ? qsTr("Besides the request window, only what is set below for this device works; the common password and code do not.")
                                                      : qsTr("No method of its own is set: it gets in only through the request window.")
                                    }
                                    if (generalSet || ownSet) {
                                        return qsTr("Besides the request window, both the common password or code and what is set for this device work.")
                                    }
                                    return qsTr("There is neither a common method nor its own: it gets in only through the request window.")
                                }
                            }

                            MethodRow {
                                Layout.fillWidth: true
                                visible: deviceBox.device.policy !== "none"
                                compact: true
                                title: qsTr("Its own password")
                                stateText: deviceBox.device.hasPassword ? qsTr("Set") : qsTr("None")
                                on: deviceBox.device.hasPassword
                                setText: deviceBox.device.hasPassword ? qsTr("Change") : qsTr("Set up", "password")
                                onSetClicked: passwordDialog.ask(deviceBox.device.fingerprint)
                                onClearClicked: {
                                    if (!hostManager.clearPassword(deviceBox.device.fingerprint)) {
                                        security.failed()
                                    }
                                }
                            }

                            MethodRow {
                                Layout.fillWidth: true
                                visible: deviceBox.device.policy !== "none"
                                compact: true
                                title: qsTr("Its own authenticator")
                                stateText: deviceBox.device.hasTotp ? qsTr("Linked") : qsTr("None")
                                on: deviceBox.device.hasTotp
                                setText: deviceBox.device.hasTotp ? qsTr("Set up again") : qsTr("Link")
                                onSetClicked: totpDialog.ask(deviceBox.device.fingerprint)
                                onClearClicked: {
                                    if (!hostManager.clearTotp(deviceBox.device.fingerprint)) {
                                        security.failed()
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // --- Those that were let in once ---
        BoxoCard {
            width: parent.width

            ColumnLayout {
                width: parent.width
                spacing: 10

                Label {
                    text: qsTr("Connected recently")
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: hostManager.recentDevices.length === 0
                          ? qsTr("Devices you have allowed to connect will appear here.")
                          : qsTr("They get in through the request window or with the common password and code. You can trust a device when nobody is connected to the computer.")
                }

                Repeater {
                    model: hostManager.recentDevices

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                font.pointSize: 11
                                text: modelData.name
                            }

                            Label {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                opacity: 0.6
                                font.pointSize: 10
                                visible: text.length > 0
                                text: security.deviceLine(modelData)
                            }
                        }

                        BoxoButton {
                            implicitHeight: 34
                            font.pointSize: 10
                            enabled: !security.locked
                            text: qsTr("Trust")
                            onClicked: trustDialog.ask(modelData)
                        }

                        BoxoButton {
                            primary: false
                            implicitHeight: 34
                            font.pointSize: 10
                            enabled: !security.locked
                            text: qsTr("Forget")
                            onClicked: {
                                if (!hostManager.forgetDevice(modelData.fingerprint)) {
                                    security.failed()
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // One way to get in: what it is, whether it is set, the buttons
    component MethodRow: RowLayout {
        id: methodRow

        property string title: ""
        property string stateText: ""
        property string setText: ""
        property bool on: false
        property bool compact: false

        signal setClicked()
        signal clearClicked()

        spacing: 10

        Rectangle {
            width: 8
            height: 8
            radius: 4
            color: methodRow.on ? "#3DDC97" : "#3A4A5E"
        }

        Label {
            font.pointSize: methodRow.compact ? 10 : 11
            text: methodRow.title
        }

        Label {
            Layout.fillWidth: true
            elide: Text.ElideRight
            opacity: 0.55
            font.pointSize: 10
            text: methodRow.stateText
        }

        BoxoButton {
            primary: false
            implicitHeight: methodRow.compact ? 32 : 36
            font.pointSize: 10
            enabled: !security.locked
            text: methodRow.setText
            onClicked: methodRow.setClicked()
        }

        BoxoButton {
            primary: false
            danger: true
            visible: methodRow.on
            implicitHeight: methodRow.compact ? 32 : 36
            font.pointSize: 10
            enabled: !security.locked
            text: qsTr("Remove")
            onClicked: methodRow.clearClicked()
        }
    }

    // --- Trust a device ---
    NavigableDialog {
        id: trustDialog
        width: Math.min(window.width - 60, 520)
        padding: 26

        property var device: ({})

        function ask(what) {
            device = what
            open()
        }

        contentItem: ColumnLayout {
            spacing: 14

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Trust the device “%1”?").arg(trustDialog.device.name || "")
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#F2C94C"
                text: qsTr("A trusted device can be given a password or an authenticator of its own — or be let in " +
                      "without asking at all. Trust only your own devices.")
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: Qt.platform.os === "windows"
                      ? qsTr("Trust alone opens nothing: the request window appears as before. " +
                             "If you choose Let in without asking, the device will connect at any time without your " +
                             "permission — a window and a message in the tray will only tell you about it.")
                      : qsTr("Trust alone opens nothing: the request window appears as before. " +
                             "If you choose Let in without asking, the device will connect at any time without your " +
                             "permission — a window at the top of the screen will only tell you about it.")
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    primary: false
                    text: qsTr("Cancel")
                    onClicked: trustDialog.close()
                }

                BoxoButton {
                    text: qsTr("Trust")
                    onClicked: {
                        trustDialog.close()
                        if (!hostManager.setTrusted(trustDialog.device.fingerprint, true)) {
                            security.failed()
                        }
                    }
                }
            }
        }
    }

    // --- Let a device in without a question ---
    NavigableDialog {
        id: noneDialog
        width: Math.min(window.width - 60, 520)
        padding: 26

        property var device: ({})

        function ask(what) {
            device = what
            open()
        }

        contentItem: ColumnLayout {
            spacing: 14

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Let “%1” in without asking?").arg(noneDialog.device.name || "")
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#F2C94C"
                text: qsTr("This device will connect to the computer without your permission: with no confirmation, code or password, " +
                      "at any time while BoxoLight accepts connections.")
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: Qt.platform.os === "windows"
                      ? qsTr("Only a window in the corner of the screen and a message in the tray will tell you about the connection — you can press Disconnect in the window. Turn this on only for your own devices.")
                      : qsTr("Only a window in the corner of the screen will tell you about the connection — you can press Disconnect in it. Turn this on only for your own devices.")
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    primary: false
                    text: qsTr("Cancel")
                    onClicked: noneDialog.close()
                }

                BoxoButton {
                    text: qsTr("Let in without asking")
                    onClicked: {
                        noneDialog.close()
                        if (!hostManager.setPolicy(noneDialog.device.fingerprint, "none")) {
                            security.failed()
                        }
                    }
                }
            }
        }
    }

    // --- A password ---
    NavigableDialog {
        id: passwordDialog
        width: Math.min(window.width - 60, 460)
        padding: 26

        property string fingerprint: ""
        readonly property bool fine: first.text.length >= 6 && first.text === second.text

        function ask(target) {
            fingerprint = target
            first.text = ""
            second.text = ""
            open()
            first.forceActiveFocus()
        }

        function save() {
            if (!fine) {
                return
            }
            var ok = hostManager.setPassword(fingerprint, first.text)
            close()
            first.text = ""
            second.text = ""
            if (!ok) {
                security.failed()
            }
        }

        contentItem: ColumnLayout {
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: passwordDialog.fingerprint.length > 0 ? qsTr("Password for this device") : qsTr("Permanent password")
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: qsTr("At least 6 characters. Whoever knows the password connects to the computer without you — choose one that cannot be guessed.")
            }

            TextField {
                id: first
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: qsTr("Password")
                selectByMouse: true
                onAccepted: second.forceActiveFocus()
            }

            TextField {
                id: second
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: qsTr("Once more")
                selectByMouse: true
                onAccepted: passwordDialog.save()
            }

            Label {
                Layout.fillWidth: true
                font.pointSize: 10
                color: "#FF8A8A"
                opacity: second.text.length > 0 && first.text !== second.text ? 1.0 : 0.0
                text: qsTr("The passwords do not match.")
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 10

                BoxoButton {
                    primary: false
                    text: qsTr("Cancel")
                    onClicked: passwordDialog.close()
                }

                BoxoButton {
                    text: qsTr("Save")
                    enabled: passwordDialog.fine
                    onClicked: passwordDialog.save()
                }
            }
        }
    }

    // --- An authenticator app ---
    NavigableDialog {
        id: totpDialog
        width: Math.min(window.width - 60, 520)
        padding: 26

        property string fingerprint: ""
        property var setup: ({})
        property string message: ""

        function ask(target) {
            fingerprint = target
            setup = hostManager.newTotp(target)
            message = ""
            totpCode.clear()
            open()
            totpCode.forceActiveFocus()
        }

        function save() {
            if (!totpCode.complete) {
                return
            }
            if (hostManager.confirmTotp(fingerprint, setup.secret, totpCode.text)) {
                close()
                setup = ({})
            }
            else if (hostManager.sessionActive) {
                close()
                security.failed()
            }
            else {
                message = qsTr("Wrong code. Check the key in the app and the time on the phone.")
                totpCode.clear()
                totpCode.forceActiveFocus()
            }
        }

        contentItem: ColumnLayout {
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Authenticator app")
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: qsTr("1. Open Google Authenticator or a similar app and add an entry with “Enter a setup key” " +
                      "(type: time-based). The key:")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: keyLabel.implicitHeight + 22
                    radius: 12
                    color: "#0B121C"
                    border.width: 1
                    border.color: "#27405C"

                    Label {
                        id: keyLabel
                        x: 14
                        width: parent.width - 28
                        anchors.verticalCenter: parent.verticalCenter
                        wrapMode: Text.Wrap
                        font.family: "monospace"
                        font.pointSize: 12
                        font.bold: true
                        color: "#7FC1F5"
                        text: totpDialog.setup.grouped || ""
                    }
                }

                BoxoButton {
                    primary: false
                    implicitHeight: 40
                    font.pointSize: 10
                    text: qsTr("Copy")
                    onClicked: hostManager.copyText(totpDialog.setup.secret || "")
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: qsTr("2. Type the 6 digits the app shows:")
            }

            PinInput {
                id: totpCode
                Layout.alignment: Qt.AlignHCenter
                length: 6
                boxWidth: 46
                onAccepted: totpDialog.save()
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#FF8A8A"
                visible: totpDialog.message.length > 0
                text: totpDialog.message
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 10

                BoxoButton {
                    primary: false
                    text: qsTr("Cancel")
                    onClicked: totpDialog.close()
                }

                BoxoButton {
                    text: qsTr("Link")
                    enabled: totpCode.complete
                    onClicked: totpDialog.save()
                }
            }
        }
    }
}
