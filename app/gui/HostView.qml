import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Controls.Material

import HostManager 1.0

// BoxoLight: "how to connect to me". The address to give to the person who
// connects, the place for their PIN, and the devices that have access.
Flickable {
    id: hostView
    objectName: "Этот компьютер"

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
                                return "К этому компьютеру можно подключиться"
                            case HostManager.Starting:
                                return "Включаем…"
                            case HostManager.NotInstalled:
                                return "Не хватает части программы"
                            case HostManager.NeedLogin:
                                return "Нужен пароль"
                            case HostManager.Failed:
                                return "Не получилось включить"
                            default:
                                return "Подключения выключены"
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
                                return hostManager.hostName + " · экран, звук, буфер обмена и файлы" +
                                       (hostManager.clipboardActive ? "" : " (буфер обмена включится вместе с переключателем)")
                            case HostManager.Starting:
                                return "Это занимает несколько секунд."
                            case HostManager.NotInstalled:
                                return "Не найдена служба трансляции экрана. Переустановите BoxoLight."
                            case HostManager.NeedLogin:
                                return "На этом компьютере уже работает другая программа трансляции экрана. " +
                                       "BoxoLight будет работать через неё — один раз введите логин и пароль её веб-панели."
                            case HostManager.Failed:
                                return hostManager.errorText
                            default:
                                return "Включите — и с другого устройства с BoxoLight можно будет управлять этим компьютером."
                            }
                        }
                    }
                }

                BoxoButton {
                    visible: hostManager.state === HostManager.NotInstalled && hostManager.canInstallSunshine
                    text: "Исправить"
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
                        placeholderText: "Логин"
                        selectByMouse: true
                        onAccepted: loginPassword.forceActiveFocus()
                    }

                    TextField {
                        id: loginPassword
                        Layout.fillWidth: true
                        placeholderText: "Пароль"
                        echoMode: TextInput.Password
                        selectByMouse: true
                        onAccepted: loginButton.clicked()
                    }

                    BoxoButton {
                        id: loginButton
                        text: "Войти"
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
                            text: "Сообщите свой адрес"
                            font.pointSize: 13
                            font.bold: true
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        opacity: 0.6
                        font.pointSize: 10
                        text: "Его вводят в BoxoLight на другом устройстве, в разделе «Подключение»."
                    }

                    Label {
                        visible: hostManager.addresses.length === 0
                        opacity: 0.6
                        font.pointSize: 11
                        text: "Нет подключения к сети."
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
                                    text: addressRow.copied ? "Скопировано" : "Копировать"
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
                        text: "Подойдёт адрес из той сети, которая у вас общая с подключающимся."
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
                            text: "Подтвердите подключение"
                            font.pointSize: 13
                            font.bold: true
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pointSize: 10
                        opacity: 0.6
                        text: "Когда кто-то подключается, в правом верхнем углу экрана появляется окошко. " +
                              "Нажмите в нём «Подтвердить» — или сообщите подключающемуся код из окошка. " +
                              "Без ответа запрос через две минуты отклоняется сам."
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
                                  ? "Сейчас подключено: " + hostManager.session.name +
                                    (hostManager.session.address ? " · " + hostManager.session.address : "")
                                  : ""
                        }
                    }

                    BoxoButton {
                        Layout.topMargin: 4
                        primary: false
                        implicitHeight: 38
                        font.pointSize: 10
                        text: "Доверенные устройства и пароли"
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
                            text: "Введите PIN подключающегося"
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
                                return "Запрос от " + hostView.request.address +
                                       (hostManager.pendingPairings.length > 1 ?
                                            " (и ещё " + (hostManager.pendingPairings.length - 1) + ")" : "") +
                                       ". Введите 4 цифры с его экрана."
                            }
                            if (hostManager.legacyPin && hostView.running) {
                                return "Введите 4 цифры, которые подключающийся видит у себя на экране."
                            }
                            return "Нужен только при первом подключении нового устройства. Поле включится, когда придёт запрос."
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
                            text: "Разрешить"
                            enabled: hostView.canEnterPin && pinInput.complete
                            onClicked: hostView.submitPin()
                        }

                        BoxoButton {
                            primary: false
                            visible: hostView.request !== null
                            text: "Отклонить"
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
                        text: "Устройства с доступом"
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
                    text: "Пока никто не подключался. Устройства, которым вы разрешили доступ, подключаются дальше без PIN."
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
                            text: "Переименовать"
                            onClicked: renameDialog.ask("Название устройства", "",
                                                        modelData.title,
                                                        function(text) { hostManager.renameClient(modelData.uuid, text) })
                        }

                        BoxoButton {
                            primary: false
                            danger: true
                            implicitHeight: 36
                            font.pointSize: 10
                            text: "Отозвать доступ"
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
                    text: "Дополнительно"
                    font.pointSize: 13
                    font.bold: true
                }

                CheckBox {
                    Layout.fillWidth: true
                    text: "Принимать подключения сразу после входа в систему"
                    font.pointSize: 11
                    checked: hostManager.autostart
                    onToggled: hostManager.autostart = checked
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.5
                    font.pointSize: 9
                    text: "Пока переключатель включён, компьютер доступен и при закрытом окне — в трее остаётся значок BoxoLight. " +
                          "Для подключения через интернет нужна общая сеть (VPN вроде Tailscale или ZeroTier) либо проброс портов на роутере."
                }

                BoxoButton {
                    Layout.topMargin: 8
                    visible: hostView.running
                    primary: false
                    implicitHeight: 38
                    font.pointSize: 10
                    text: "Расширенные настройки трансляции"
                    onClicked: hostManager.openWebUi()
                }
            }
        }
    }
}
