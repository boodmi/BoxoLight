#include "boxoshell.h"
#include "backend/boxolang.h"
#include "boxotray.h"

#include <QEvent>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QCoreApplication>
#include <QProcess>
#include <QSettings>

#define SER_CLOSEACTION "closeaction"

BoxoShell::BoxoShell(QObject* parent)
    : QObject(parent),
      m_Tray(new BoxoTray(this))
{
    // Queued: showing the window removes the icon that is telling us this
    connect(m_Tray, &BoxoTray::activated, this, [this]() {
        emit showRequested(QString());
    }, Qt::QueuedConnection);

    // Quitting asks every window whether it agrees to close. Ours would
    // answer with the "close or tray" question, so it has to know.
    qApp->installEventFilter(this);
}

bool BoxoShell::eventFilter(QObject* object, QEvent* event)
{
    if (object == qApp && event->type() == QEvent::Quit && !m_Quitting) {
        m_Quitting = true;
        emit quittingChanged();
    }
    return QObject::eventFilter(object, event);
}

QString BoxoShell::serverName()
{
    QString name = "boxolight-ui";
#ifndef Q_OS_WIN32
    name += "-" + QString::fromLocal8Bit(qgetenv("USER"));
#endif
    return name;
}

bool BoxoShell::sessionMode()
{
    return !qEnvironmentVariableIsEmpty("BOXOLIGHT_SESSION");
}

bool BoxoShell::startSession(QString address, int delayMs)
{
    address = address.trimmed();
    if (address.isEmpty()) {
        return false;
    }

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("BOXOLIGHT_SESSION", "1");
    if (delayMs > 0) {
        environment.insert("BOXOLIGHT_SESSION_DELAY", QString::number(delayMs));
    }
    else {
        environment.remove("BOXOLIGHT_SESSION_DELAY");
    }
    process.setProcessEnvironment(environment);
    process.setProgram(QCoreApplication::applicationFilePath());
    process.setArguments(QStringList() << address);
    return process.startDetached();
}

void BoxoShell::notifyMain(QString what)
{
    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (socket.waitForConnected(300)) {
        socket.write("session " + what.toUtf8() + "\n");
        socket.flush();
        socket.waitForBytesWritten(500);
        socket.disconnectFromServer();
    }
}

void BoxoShell::showMainWindow()
{
    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (socket.waitForConnected(300)) {
        socket.write("show \n");
        socket.flush();
        socket.waitForBytesWritten(500);
        socket.disconnectFromServer();
        return;
    }

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.remove("BOXOLIGHT_SESSION");
    environment.remove("BOXOLIGHT_SESSION_DELAY");
    process.setProcessEnvironment(environment);
    process.setProgram(QCoreApplication::applicationFilePath());
    process.startDetached();
}

QString BoxoShell::closeAction() const
{
    QString action = QSettings().value(SER_CLOSEACTION, "ask").toString();
    return (action == "tray" || action == "quit") ? action : "ask";
}

void BoxoShell::setCloseAction(QString action)
{
    if (action != closeAction()) {
        QSettings().setValue(SER_CLOSEACTION, action);
        emit closeActionChanged();
    }
}

bool BoxoShell::trayAvailable() const
{
    return BoxoTray::available();
}

void BoxoShell::hideToTray()
{
    QVector<BoxoTray::Item> items;
    items.append({ Tr("Open BoxoLight"), [this]() { emit showRequested(QString()); } });
    items.append({ QString(), nullptr });
    items.append({ Tr("Quit"), [this]() { emit quitRequested(); } });
    m_Tray->show("BoxoLight", items);
}

void BoxoShell::windowShown()
{
    m_Tray->hide();
}

bool BoxoShell::handOverToRunningInstance(const QString& address)
{
    // Tests run many of us side by side without a screen
    if (QGuiApplication::platformName() == "offscreen") {
        return false;
    }

    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (socket.waitForConnected(300)) {
        socket.write("show " + address.toUtf8() + "\n");
        socket.flush();
        socket.waitForBytesWritten(500);
        socket.disconnectFromServer();
        return true;
    }

    QLocalServer::removeServer(serverName());
    m_Server.setSocketOptions(QLocalServer::UserAccessOption);
    m_Server.listen(serverName());
    connect(&m_Server, &QLocalServer::newConnection, this, [this]() {
        while (QLocalSocket* client = m_Server.nextPendingConnection()) {
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
            connect(client, &QLocalSocket::readyRead, this, [this, client]() {
                if (client->canReadLine()) {
                    QString line = QString::fromUtf8(client->readLine()).trimmed();
                    if (line.startsWith("show")) {
                        emit showRequested(line.mid(4).trimmed());
                    }
                    else if (line.startsWith("session ")) {
                        emit sessionNotice(line.mid(8).trimmed());
                    }
                }
            });
        }
    });
    return false;
}
