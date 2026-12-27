import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import HostManager 1.0

// BoxoLight: the journal of connections. Who came to this computer and how
// they were let in, and where this computer connected to.
Item {
    id: journalView
    objectName: qsTr("Journal")

    // The Mac version only connects to other computers
    readonly property bool hostSide: Qt.platform.os !== "osx"
    property bool incoming: hostSide
    property var entries: []

    function reload() {
        entries = hostManager.journal(incoming)
    }

    function resultText(entry) {
        if (entry.result === "session") {
            if (entry.active) {
                return qsTr("Connected now")
            }
            if (entry.ended === "kicked") {
                return entry.duration.length > 0 ? qsTr("Disconnected from here after %1").arg(entry.duration)
                                                 : qsTr("Disconnected from here")
            }
            return entry.duration.length > 0 ? qsTr("Session of %1").arg(entry.duration) : qsTr("Session")
        }
        if (entry.result === "allowed") {
            return qsTr("Let in, the session did not start")
        }
        if (entry.result === "declined") {
            return qsTr("Declined")
        }
        if (entry.result === "timeout") {
            return qsTr("Nobody answered the request")
        }
        if (entry.result === "attempts") {
            return qsTr("Too many wrong attempts")
        }
        if (entry.result === "cancelled") {
            return qsTr("Gave up waiting")
        }
        return qsTr("Did not connect")
    }

    function howText(entry) {
        switch (entry.how) {
        case "button": return qsTr("allowed in the request window")
        case "code": return qsTr("by the code from the window")
        case "password": return qsTr("by the general password")
        case "totp": return qsTr("by the general authenticator code")
        case "password-own": return qsTr("by the password of the device")
        case "totp-own": return qsTr("by the authenticator code of the device")
        case "none": return qsTr("let in without a request")
        }
        return entry.how
    }

    function resultColor(entry) {
        if (entry.result === "session" || entry.result === "allowed") {
            return entry.active ? "#3DDC84" : "#4FA3E3"
        }
        if (entry.result === "cancelled") {
            return "#8FA3B8"
        }
        return "#FF6B6B"
    }

    StackView.onActivated: {
        toolBar.visible = true
        reload()
    }

    onIncomingChanged: reload()

    Timer {
        interval: 3000
        running: journalView.StackView.status === StackView.Active
        repeat: true
        onTriggered: journalView.reload()
    }

    Label {
        id: title
        x: 28
        height: 64
        verticalAlignment: Text.AlignVCenter
        text: qsTr("Journal")
        font.pointSize: 20
        font.bold: true
    }

    Row {
        visible: journalView.hostSide
        anchors.left: title.right
        anchors.leftMargin: 26
        anchors.verticalCenter: title.verticalCenter
        spacing: 6

        TabChip {
            text: qsTr("To this computer")
            selected: journalView.incoming
            onClicked: journalView.incoming = true
        }

        TabChip {
            text: qsTr("From this computer")
            selected: !journalView.incoming
            onClicked: journalView.incoming = false
        }
    }

    BoxoButton {
        anchors.right: parent.right
        anchors.rightMargin: 28
        anchors.verticalCenter: title.verticalCenter
        visible: journalView.entries.length > 0
        primary: false
        text: qsTr("Clear")
        onClicked: {
            hostManager.clearJournal(journalView.incoming)
            journalView.reload()
        }
    }

    Column {
        visible: journalView.entries.length === 0
        anchors.centerIn: parent
        spacing: 10

        Image {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 56
            height: 56
            sourceSize.width: 112
            sourceSize.height: 112
            source: "qrc:/res/nav_journal.svg"
            opacity: 0.25
        }

        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Nothing here yet")
            font.pointSize: 13
            opacity: 0.7
        }

        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(420, journalView.width - 80)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: journalView.incoming ? qsTr("Every attempt to connect to this computer is written down here: who, when, how they were let in and for how long.")
                                       : qsTr("The computers you connected to from here are written down here.")
            font.pointSize: 10
            opacity: 0.5
        }
    }

    ListView {
        id: list
        anchors.top: title.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 28
        anchors.rightMargin: 28
        bottomMargin: 24
        spacing: 8
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: journalView.entries

        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            id: row
            required property var modelData

            width: Math.min(list.width, 980)
            height: Math.max(64, texts.implicitHeight + 24)
            radius: 14
            color: "#121E2D"
            border.width: 1
            border.color: "#1D2C40"

            Rectangle {
                id: mark
                anchors.left: parent.left
                anchors.leftMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                width: 10
                height: 10
                radius: 5
                color: journalView.resultColor(row.modelData)
            }

            Column {
                id: texts
                anchors.left: mark.right
                anchors.leftMargin: 14
                anchors.right: whenLabel.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                Row {
                    spacing: 8
                    width: parent.width

                    Label {
                        text: row.modelData.name.length > 0 ? row.modelData.name : row.modelData.address
                        font.pointSize: 11
                        font.bold: true
                        elide: Text.ElideRight
                        width: Math.min(implicitWidth, parent.width - (trustedTag.visible ? trustedTag.width + 8 : 0))
                    }

                    Rectangle {
                        id: trustedTag
                        visible: row.modelData.trusted
                        anchors.verticalCenter: parent.verticalCenter
                        width: trustedLabel.implicitWidth + 14
                        height: 20
                        radius: 10
                        color: "#17304A"

                        Label {
                            id: trustedLabel
                            anchors.centerIn: parent
                            text: qsTr("trusted")
                            font.pointSize: 8
                            color: "#8CC6F2"
                        }
                    }
                }

                Label {
                    width: parent.width
                    elide: Text.ElideRight
                    visible: text.length > 0
                    text: {
                        var parts = []
                        if (row.modelData.user.length > 0) {
                            parts.push(row.modelData.user)
                        }
                        if (row.modelData.address.length > 0 && row.modelData.name.length > 0) {
                            parts.push(row.modelData.address)
                        }
                        return parts.join(" · ")
                    }
                    font.pointSize: 9
                    opacity: 0.55
                }

                Label {
                    width: parent.width
                    wrapMode: Text.WordWrap
                    text: {
                        var line = journalView.resultText(row.modelData)
                        if (row.modelData.how.length > 0 &&
                                (row.modelData.result === "session" || row.modelData.result === "allowed")) {
                            line += " · " + journalView.howText(row.modelData)
                        }
                        if (row.modelData.text.length > 0) {
                            line += " · " + row.modelData.text
                        }
                        return line
                    }
                    font.pointSize: 10
                    color: journalView.resultColor(row.modelData)
                }
            }

            Label {
                id: whenLabel
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: row.modelData.when
                font.pointSize: 9
                opacity: 0.55
            }
        }
    }
}
