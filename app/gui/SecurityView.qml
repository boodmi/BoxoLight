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
            parts.push("был " + device.seen)
        }
        return parts.join(" · ")
    }

    function failed() {
        notice.text = hostManager.sessionActive
                ? "Пока к компьютеру подключены, менять это нельзя."
                : "Не получилось сохранить. Попробуйте ещё раз."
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
                noneDialog.ask({ name: "Ноутбук", fingerprint: "" })
            }
            else if (what === "trust") {
                trustDialog.ask({ name: "Ноутбук", fingerprint: "" })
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
                      ? "Сейчас к этому компьютеру подключены, и мышью может управлять другой человек. " +
                        "Поэтому до конца сеанса здесь ничего нельзя изменить."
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
                    text: "Сейчас подключено"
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
                          ? "К этому компьютеру никто не подключён."
                          : "Компьютер сейчас не принимает подключения."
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
                                  (hostManager.session.trusted ? "  · доверенное" : "")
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
                                    parts.push("с " + hostManager.session.since)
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
                        text: "Отключить"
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
                    text: "Вход для всех устройств"
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: "При каждом подключении в углу экрана появляется окошко запроса: «Подтвердить», «Отклонить» и код, " +
                          "который можно сообщить подключающемуся. Постоянный пароль и приложение-аутентификатор — " +
                          "ещё два способа войти, когда у компьютера никого нет. Они действуют для всех устройств."
                }

                MethodRow {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    title: "Постоянный пароль"
                    stateText: hostManager.hasPassword ? "Задан" : "Не задан"
                    on: hostManager.hasPassword
                    setText: hostManager.hasPassword ? "Изменить" : "Задать"
                    onSetClicked: passwordDialog.ask("")
                    onClearClicked: {
                        if (!hostManager.clearPassword("")) {
                            security.failed()
                        }
                    }
                }

                MethodRow {
                    Layout.fillWidth: true
                    title: "Приложение-аутентификатор (2FA)"
                    stateText: hostManager.hasTotp ? "Подключено" : "Не подключено"
                    on: hostManager.hasTotp
                    setText: hostManager.hasTotp ? "Перенастроить" : "Подключить"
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
                    text: "Аппаратные ключи появятся в одной из следующих версий."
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
                    text: "Доверенные устройства"
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: hostManager.trustedDevices.length === 0
                          ? "Пока никому. Доверенному устройству можно задать свой пароль или аутентификатор либо разрешить входить без запроса. Доверить можно устройство из списка ниже — после того как оно хотя бы раз подключилось."
                          : "Окошко запроса появляется и для них. Для каждого можно задать свой пароль или аутентификатор — или разрешить входить без запроса."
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
                                    text: "Больше не доверять"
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
                                        { id: "general", text: "Как у всех и свой" },
                                        { id: "own", text: "Только свой" },
                                        { id: "none", text: "Впускать без запроса" }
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
                                        return "Подключается сразу: ни пароля, ни кода, ни подтверждения. Окошко только сообщит об этом и предложит «Отключить»."
                                    }
                                    if (deviceBox.device.policy === "own") {
                                        return ownSet ? "Кроме окошка запроса подойдёт только то, что задано ниже для этого устройства; общий пароль и код — нет."
                                                      : "Свой способ не задан: войдёт только через окошко запроса."
                                    }
                                    if (generalSet || ownSet) {
                                        return "Кроме окошка запроса подойдёт и общий пароль или код, и то, что задано для этого устройства."
                                    }
                                    return "Ни общего, ни своего способа нет: войдёт только через окошко запроса."
                                }
                            }

                            MethodRow {
                                Layout.fillWidth: true
                                visible: deviceBox.device.policy !== "none"
                                compact: true
                                title: "Свой пароль"
                                stateText: deviceBox.device.hasPassword ? "Задан" : "Нет"
                                on: deviceBox.device.hasPassword
                                setText: deviceBox.device.hasPassword ? "Изменить" : "Задать"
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
                                title: "Свой аутентификатор"
                                stateText: deviceBox.device.hasTotp ? "Подключён" : "Нет"
                                on: deviceBox.device.hasTotp
                                setText: deviceBox.device.hasTotp ? "Перенастроить" : "Подключить"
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
                    text: "Недавно подключались"
                    font.pointSize: 13
                    font.bold: true
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.6
                    font.pointSize: 10
                    text: hostManager.recentDevices.length === 0
                          ? "Здесь появятся устройства, которым вы разрешили подключиться."
                          : "Входят через окошко запроса или по общему паролю и коду. Доверить можно, когда к компьютеру никто не подключён."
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
                            text: "Доверить"
                            onClicked: trustDialog.ask(modelData)
                        }

                        BoxoButton {
                            primary: false
                            implicitHeight: 34
                            font.pointSize: 10
                            enabled: !security.locked
                            text: "Забыть"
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
            text: "Убрать"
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
                text: "Доверить устройству «" + (trustDialog.device.name || "") + "»?"
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#F2C94C"
                text: "Доверенному устройству можно задать свой пароль или аутентификатор — или разрешить входить " +
                      "вообще без запроса. Доверяйте только своим устройствам."
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: "Само по себе доверие ничего не открывает: окошко запроса появляется, как и раньше. " +
                      "Если выберете «Впускать без запроса», устройство будет подключаться в любое время без вашего " +
                      "разрешения — окошко " + (Qt.platform.os === "windows" ? "и сообщение в трее" : "вверху экрана") +
                      " только сообщит об этом."
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    primary: false
                    text: "Отмена"
                    onClicked: trustDialog.close()
                }

                BoxoButton {
                    text: "Доверить"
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
                text: "Впускать «" + (noneDialog.device.name || "") + "» без запроса?"
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pointSize: 10
                color: "#F2C94C"
                text: "Это устройство будет подключаться к компьютеру без вашего разрешения: без подтверждения, кода и пароля, " +
                      "в любое время, пока BoxoLight принимает подключения."
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: "О подключении сообщит только окошко в углу экрана" +
                      (Qt.platform.os === "windows" ? " и сообщение в трее" : "") +
                      " — в нём можно нажать «Отключить». Включайте это только для своих устройств."
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Layout.topMargin: 6
                spacing: 10

                BoxoButton {
                    primary: false
                    text: "Отмена"
                    onClicked: noneDialog.close()
                }

                BoxoButton {
                    text: "Впускать без запроса"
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
                text: passwordDialog.fingerprint.length > 0 ? "Пароль для этого устройства" : "Постоянный пароль"
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: "Не короче 6 символов. Кто знает пароль, подключится к компьютеру без вас — выберите такой, который не подобрать."
            }

            TextField {
                id: first
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: "Пароль"
                selectByMouse: true
                onAccepted: second.forceActiveFocus()
            }

            TextField {
                id: second
                Layout.fillWidth: true
                echoMode: TextInput.Password
                placeholderText: "Ещё раз"
                selectByMouse: true
                onAccepted: passwordDialog.save()
            }

            Label {
                Layout.fillWidth: true
                font.pointSize: 10
                color: "#FF8A8A"
                opacity: second.text.length > 0 && first.text !== second.text ? 1.0 : 0.0
                text: "Пароли не совпадают."
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 10

                BoxoButton {
                    primary: false
                    text: "Отмена"
                    onClicked: passwordDialog.close()
                }

                BoxoButton {
                    text: "Сохранить"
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
                message = "Код не подошёл. Проверьте ключ в приложении и время на телефоне."
                totpCode.clear()
                totpCode.forceActiveFocus()
            }
        }

        contentItem: ColumnLayout {
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: "Приложение-аутентификатор"
                font.pointSize: 15
                font.bold: true
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: "1. Откройте Google Authenticator или похожее приложение и добавьте запись «Ввести ключ настройки» " +
                      "(тип — по времени). Ключ:"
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
                    text: "Скопировать"
                    onClicked: hostManager.copyText(totpDialog.setup.secret || "")
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                font.pointSize: 10
                text: "2. Введите 6 цифр, которые показывает приложение:"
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
                    text: "Отмена"
                    onClicked: totpDialog.close()
                }

                BoxoButton {
                    text: "Подключить"
                    enabled: totpCode.complete
                    onClicked: totpDialog.save()
                }
            }
        }
    }
}
