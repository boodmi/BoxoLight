#include "boxoshell.h"
#include "backend/boxolang.h"
#include "boxotray.h"

#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QCoreApplication>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QThread>

#include <atomic>

#define SER_CLOSEACTION "closeaction"

// A window of a connection tells the main window that it is alive this
// often, and for this long at most: one that hangs is not waited for forever
#define BEAT_INTERVAL_MS 3000
#define BEAT_LIMIT_MS 120000

// How long the main window may take to answer a notice
#define NOTICE_ANSWER_MS 1500

static std::atomic<bool> s_Beating(false);
static std::atomic<bool> s_StopAsked(false);
static std::atomic<BoxoShell*> s_Instance(nullptr);
// Only the GUI thread touches these two
static bool s_Listening = false;
static QString s_StartedSessionId;

// The signs of life come from a thread of their own: the window is busy at
// times (loading, trying the decoders) and must not look dead meanwhile.
class SessionBeat : public QThread
{
public:
    using QThread::QThread;

protected:
    void run() override
    {
        QElapsedTimer total;
        total.start();
        while (s_Beating && !isInterruptionRequested() && total.elapsed() < BEAT_LIMIT_MS) {
            BoxoShell::notifyMain("alive");
            for (int i = 0; i < BEAT_INTERVAL_MS / 100 && s_Beating && !isInterruptionRequested(); i++) {
                QThread::msleep(100);
            }
        }
    }
};

BoxoShell::BoxoShell(QObject* parent)
    : QObject(parent),
      m_Tray(new BoxoTray(this))
{
    s_Instance = this;

    // A window of a connection that a main window waits for
    if (sessionMode() && !sessionId().isEmpty()) {
        s_Beating = true;
        m_Beat = new SessionBeat(this);
        m_Beat->start();
        // Stopped before the program is taken apart, not while
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
            s_Beating = false;
            m_Beat->requestInterruption();
            m_Beat->wait(3000);
        });
    }

    // Queued: showing the window removes the icon that is telling us this
    connect(m_Tray, &BoxoTray::activated, this, [this]() {
        emit showRequested(QString());
    }, Qt::QueuedConnection);

    // Quitting asks every window whether it agrees to close. Ours would
    // answer with the "close or tray" question, so it has to know.
    qApp->installEventFilter(this);
}

BoxoShell::~BoxoShell()
{
    s_Beating = false;
    if (m_Beat != nullptr) {
        m_Beat->requestInterruption();
        m_Beat->wait();
    }
    s_Instance = nullptr;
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
    // For the tests: windows under test talk under a name of their own, so
    // they neither find nor disturb the BoxoLight the user is running
    QString own = qEnvironmentVariable("BOXOLIGHT_UI_SOCKET");
    if (!own.isEmpty()) {
        return own;
    }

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

QString BoxoShell::sessionId()
{
    return qEnvironmentVariable("BOXOLIGHT_SESSION_ID");
}

QString BoxoShell::startedSessionId()
{
    return s_StartedSessionId;
}

bool BoxoShell::startSession(QString address, int delayMs)
{
    s_StartedSessionId.clear();

    address = address.trimmed();
    if (address.isEmpty()) {
        return false;
    }

    // The window signs its notices with this name - if we can hear them at
    // all. Without a name it behaves the way it did before the notices.
    QString id;
    if (s_Listening) {
        id = QString::number(QRandomGenerator::global()->generate64(), 36);
    }

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("BOXOLIGHT_SESSION", "1");
    if (id.isEmpty()) {
        environment.remove("BOXOLIGHT_SESSION_ID");
    }
    else {
        environment.insert("BOXOLIGHT_SESSION_ID", id);
    }
    if (delayMs > 0) {
        environment.insert("BOXOLIGHT_SESSION_DELAY", QString::number(delayMs));
    }
    else {
        environment.remove("BOXOLIGHT_SESSION_DELAY");
    }
    process.setProcessEnvironment(environment);
    process.setProgram(QCoreApplication::applicationFilePath());
    process.setArguments(QStringList() << address);
    if (!process.startDetached()) {
        return false;
    }
    s_StartedSessionId = id;
    return true;
}

// Runs on the GUI thread and on the thread of the signs of life
bool BoxoShell::notifyMain(QString what, QString text)
{
    QString id = sessionId();
    QByteArray line;
    if (id.isEmpty()) {
        // Nobody gave this window a name: it was started by hand, or by a
        // main window of a version before 1.7.2 (the program was updated
        // under it), which knows these two words only and shows no errors
        // of ours.
        if (what != "started" && what != "shown") {
            return false;
        }
        line = "session " + what.toLatin1() + "\n";
    }
    else {
        // The text may be anything, in several lines: base64 keeps it one word
        line = "session " + id.toLatin1() + " " + what.toLatin1() + " " + text.toUtf8().toBase64() + "\n";
    }

    bool last = what == "started" || what == "shown" || what == "failed" || what == "handback";
    if (last) {
        // Nothing is waited for after these
        s_Beating = false;
    }

    QLocalSocket socket;
    socket.connectToServer(serverName());
    if (!socket.waitForConnected(300)) {
        return false;
    }
    socket.write(line);
    socket.flush();
    socket.waitForBytesWritten(500);

    if (id.isEmpty() || what == "started" || what == "shown") {
        // Nothing depends on the answer to these, and the picture must not wait
        socket.disconnectFromServer();
        return !id.isEmpty();
    }

    // The main window answers whether it knows this window and still waits for it
    QElapsedTimer timer;
    timer.start();
    while (!socket.canReadLine() && timer.elapsed() < NOTICE_ANSWER_MS &&
           socket.state() == QLocalSocket::ConnectedState) {
        socket.waitForReadyRead(qMax(1, NOTICE_ANSWER_MS - (int)timer.elapsed()));
    }
    QByteArray answer = socket.readLine().trimmed();
    socket.disconnectFromServer();

    if (answer == "stop") {
        // Cancel was pressed in the main window. The GUI thread decides
        // whether it is not too late for that.
        s_StopAsked = true;
        BoxoShell* shell = s_Instance;
        if (shell != nullptr) {
            QMetaObject::invokeMethod(shell, [shell]() {
                emit shell->stopRequested();
            }, Qt::QueuedConnection);
        }
        return true;
    }
    return answer == "ok";
}

bool BoxoShell::stopAsked()
{
    return s_StopAsked;
}

void BoxoShell::answerNotice(QString answer)
{
    m_NoticeAnswer = answer;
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
    environment.remove("BOXOLIGHT_SESSION_ID");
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
    // Tests run many of us side by side without a screen (unless a test
    // gives its windows a name of their own to talk under)
    if (QGuiApplication::platformName() == "offscreen" && qEnvironmentVariableIsEmpty("BOXOLIGHT_UI_SOCKET")) {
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
    // The windows of the connections are given names only if we can hear them
    s_Listening = m_Server.isListening();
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
                        // "session <id> <what> <text in base64>" - or just
                        // "session <what>" from a window of a version
                        // before 1.7.2, which waits for no answer
                        const QStringList words = line.mid(8).split(' ', Qt::SkipEmptyParts);
                        if (words.size() < 2) {
                            emit sessionNotice(QString(), words.value(0), QString());
                            return;
                        }

                        QString text = QString::fromUtf8(QByteArray::fromBase64(words.value(2).toLatin1())).left(2000);
                        QPointer<QLocalSocket> guard(client);
                        // Whoever handles the notice says what to answer
                        // (answerNotice). Nobody does: we do not know that window.
                        m_NoticeAnswer = "unknown";
                        emit sessionNotice(words[0], words[1], text);
                        if (!guard.isNull() && guard->state() == QLocalSocket::ConnectedState) {
                            guard->write(m_NoticeAnswer.toLatin1() + "\n");
                            guard->flush();
                        }
                    }
                }
            });
        }
    });
    return false;
}
