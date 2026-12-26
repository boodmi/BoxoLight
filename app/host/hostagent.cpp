#include "hostagent.h"
#include "hostconfig.h"
#include "clipsync.h"
#include "boxotray.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QProcess>
#include <QTimer>
#include <QVector>

#include <cstring>

#ifdef Q_OS_UNIX
#include <QSocketNotifier>
#include <signal.h>
#include <unistd.h>
#endif

namespace
{

QFile* s_LogFile;
QMutex s_LogMutex;

void logHandler(QtMsgType type, const QMessageLogContext&, const QString& message)
{
    static const char* k_Levels[] = {"debug", "warn", "error", "fatal", "info"};
    QMutexLocker lock(&s_LogMutex);
    if (s_LogFile != nullptr) {
        s_LogFile->write(QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss ").toUtf8());
        s_LogFile->write(k_Levels[qBound(0, (int)type, 4)]);
        s_LogFile->write(": ");
        s_LogFile->write(message.toUtf8());
        s_LogFile->write("\n");
        s_LogFile->flush();
    }
}

#ifdef Q_OS_UNIX
int s_SignalPipe[2];

void onSignal(int)
{
    char byte = 1;
    ssize_t ignored = write(s_SignalPipe[1], &byte, 1);
    (void)ignored;
}
#endif

class Agent : public QObject
{
public:
    Agent()
    {
        connect(&m_Control, &QLocalServer::newConnection, this, &Agent::onControlConnection);
        connect(&m_Sunshine, &QProcess::finished, this, &Agent::onSunshineFinished);
        connect(&m_Sunshine, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                m_Error = "Sunshine failed to start";
                qWarning() << m_Error << m_Sunshine.errorString();
            }
        });
        connect(&m_ClipTimer, &QTimer::timeout, this, &Agent::startClipboard);
        connect(&m_Tray, &BoxoTray::activated, this, []() { HostConfig::openMainWindow(); });
    }

    bool start()
    {
        QLocalServer::removeServer(HostConfig::controlName());
        m_Control.setSocketOptions(QLocalServer::UserAccessOption);
        if (!m_Control.listen(HostConfig::controlName())) {
            qWarning() << "Can't create the control socket:" << m_Control.errorString();
            return false;
        }

        if (HostConfig::sunshineListening()) {
            // Somebody else runs Sunshine here (a system service, most likely).
            // We leave it alone and only add the clipboard channel.
            m_Mode = "external";
            qInfo() << "Sunshine is already running, using it as it is";
        }
        else {
            m_SunshinePath = HostConfig::findSunshine();
            if (m_SunshinePath.isEmpty()) {
                m_Mode = "none";
                m_Error = "Sunshine is not installed";
                qWarning() << m_Error;
            }
            else {
                m_Mode = "managed";
                startSunshine();
            }
        }

        m_ClipTimer.start(2000);
        startClipboard();

        // The desktop's tray may come up later than we do (start at login)
        connect(&m_TrayTimer, &QTimer::timeout, this, &Agent::showTray);
        m_TrayTimer.start(5000);
        showTray();
        return true;
    }

    void shutdown()
    {
        m_Quitting = true;
        m_ClipTimer.stop();
        m_TrayTimer.stop();
        m_Tray.hide();
        delete m_Clip;
        m_Clip = nullptr;

        if (m_Sunshine.state() != QProcess::NotRunning) {
            qInfo() << "Stopping Sunshine";
            m_Sunshine.terminate();
            if (!m_Sunshine.waitForFinished(5000)) {
                m_Sunshine.kill();
                m_Sunshine.waitForFinished(2000);
            }
        }
    }

private:
    void showTray()
    {
        if (m_Tray.isShown() || ++m_TrayAttempts > 24) {
            m_TrayTimer.stop();
            return;
        }

        QVector<BoxoTray::Item> items;
        items.append({ "Компьютер доступен для подключения", nullptr });
        items.append({ QString(), nullptr });
        items.append({ "Открыть BoxoLight", []() { HostConfig::openMainWindow(); } });
        items.append({ "Перестать принимать подключения", []() { QCoreApplication::quit(); } });

        if (m_Tray.show("BoxoLight — компьютер доступен для подключения", items)) {
            qInfo() << "Tray icon shown";
            m_TrayTimer.stop();
        }
    }

    void startSunshine()
    {
        QString config = HostConfig::ensureManagedConfig();
        qInfo() << "Starting" << m_SunshinePath << config;

        m_Sunshine.setProgram(m_SunshinePath);
        m_Sunshine.setArguments(QStringList() << config);
        m_Sunshine.setWorkingDirectory(QFileInfo(m_SunshinePath).absolutePath());
        m_Sunshine.setProcessChannelMode(QProcess::MergedChannels);
        m_Sunshine.setStandardOutputFile(HostConfig::hostDir() + "/sunshine-output.log");
        m_Sunshine.start();
        m_LastStart = QDateTime::currentDateTime();
    }

    void onSunshineFinished(int exitCode, QProcess::ExitStatus)
    {
        if (m_Quitting) {
            return;
        }

        qWarning() << "Sunshine exited with code" << exitCode;

        // Sunshine restarts itself this way after its settings are changed,
        // and it can crash too. Bring it back, but not in a tight loop.
        if (m_LastStart.secsTo(QDateTime::currentDateTime()) > 60) {
            m_QuickFailures = 0;
        }
        if (++m_QuickFailures > 5) {
            m_Error = "Sunshine keeps exiting, see sunshine.log";
            qWarning() << m_Error;
            return;
        }
        QTimer::singleShot(2000, this, [this]() {
            if (!m_Quitting && m_Sunshine.state() == QProcess::NotRunning) {
                startSunshine();
            }
        });
    }

    void startClipboard()
    {
        if (m_Clip != nullptr || m_Mode == "none") {
            return;
        }

        // A fresh Sunshine creates its certificate a moment after it starts
        HostConfig::Identity id = HostConfig::identity(m_Mode == "managed");
        if (!QFileInfo(id.certPath).isReadable() || !QFileInfo(id.keyPath).isReadable()) {
            return;
        }

        m_Clip = new ClipLink(this);
        m_Clip->startServer(HostConfig::clipPort(), id.certPath, id.keyPath, id.statePath);
        connect(m_Clip, &ClipLink::dropReceived, this, [this](QString directory, int count) {
            qInfo() << "Received" << count << "dropped item(s) into" << directory;
            m_Tray.showMessage("BoxoLight", QString("Получено файлов: %1. Папка: %2").arg(count).arg(directory));
        });
        m_ClipTimer.stop();
    }

    void onControlConnection()
    {
        while (QLocalSocket* socket = m_Control.nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket]() {
                if (!socket->canReadLine()) {
                    return;
                }

                QByteArray command = socket->readLine().trimmed();
                if (command == "quit") {
                    socket->write("ok\n");
                    socket->flush();
                    QMetaObject::invokeMethod(qApp, "quit", Qt::QueuedConnection);
                }
                else {
                    QJsonObject status;
                    status["mode"] = m_Mode;
                    status["sunshine"] = m_Mode == "external" || m_Sunshine.state() == QProcess::Running;
                    status["clipboard"] = m_Clip != nullptr;
                    status["error"] = m_Error;
                    socket->write(QJsonDocument(status).toJson(QJsonDocument::Compact) + "\n");
                    socket->flush();
                }
            });
        }
    }

    QLocalServer m_Control;
    QProcess m_Sunshine;
    QString m_SunshinePath;
    QString m_Mode;
    QString m_Error;
    QTimer m_ClipTimer;
    QTimer m_TrayTimer;
    BoxoTray m_Tray;
    int m_TrayAttempts = 0;
    ClipLink* m_Clip = nullptr;
    QDateTime m_LastStart;
    int m_QuickFailures = 0;
    bool m_Quitting = false;
};

}

bool HostAgent::requested(int argc, char* argv[])
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host-agent") == 0 || strcmp(argv[i], "--host-stop") == 0) {
            return true;
        }
    }
    return false;
}

int HostAgent::run(int argc, char* argv[])
{
    QCoreApplication::setOrganizationName("Boxolith");
    QCoreApplication::setOrganizationDomain("boxolith.com");
    QCoreApplication::setApplicationName("BoxoLight");

    // "--host-stop" asks the running agent to stop (used by the installer)
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host-stop") == 0) {
            QCoreApplication app(argc, argv);
            HostConfig::agentCommand("quit", 2000);
            return 0;
        }
    }

    QVector<char*> arguments;
    for (int i = 0; i < argc; i++) {
        arguments.append(argv[i]);
    }
#ifdef Q_OS_LINUX
    // A Wayland program without a focused window can't see the clipboard.
    // Through X11 (XWayland) it can, so the agent prefers that. Passed as an
    // argument and not through the environment, which Sunshine and the main
    // window started from here would inherit.
    static char platformOption[] = "-platform";
    static char platformXcb[] = "xcb";
    static char platformOffscreen[] = "offscreen";
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        arguments.append(platformOption);
        arguments.append(qEnvironmentVariableIsEmpty("DISPLAY") ? platformOffscreen : platformXcb);
    }
#endif
    arguments.append(nullptr);
    int argumentCount = arguments.size() - 1;

    QGuiApplication app(argumentCount, arguments.data());
    app.setQuitOnLastWindowClosed(false);

    QFile logFile(HostConfig::hostDir() + "/agent.log");
    if (logFile.open(logFile.size() > 1024 * 1024 ? QIODevice::WriteOnly | QIODevice::Truncate :
                                                    QIODevice::WriteOnly | QIODevice::Append)) {
        s_LogFile = &logFile;
        qInstallMessageHandler(logHandler);
    }

    // One agent per user is enough
    if (!HostConfig::agentCommand("status").isEmpty()) {
        return 0;
    }

    qInfo() << "BoxoLight host agent started, platform" << QGuiApplication::platformName();

#ifdef Q_OS_UNIX
    QSocketNotifier* signalNotifier = nullptr;
    if (pipe(s_SignalPipe) == 0) {
        signalNotifier = new QSocketNotifier(s_SignalPipe[0], QSocketNotifier::Read, &app);
        QObject::connect(signalNotifier, &QSocketNotifier::activated, &app, &QCoreApplication::quit);
        signal(SIGTERM, onSignal);
        signal(SIGINT, onSignal);
        signal(SIGHUP, onSignal);
    }
#endif

    int result = 1;
    {
        Agent agent;
        if (agent.start()) {
            result = app.exec();
        }
        agent.shutdown();
    }

    qInfo() << "BoxoLight host agent stopped";
    qInstallMessageHandler(nullptr);
    s_LogFile = nullptr;
    return result;
}
