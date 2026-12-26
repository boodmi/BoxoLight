#include "hostagent.h"
#include "hostconfig.h"
#include "clipsync.h"
#include "boxotray.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSslCertificate>

#include <memory>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QProcess>
#include <QThread>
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
        connect(&m_WatchTimer, &QTimer::timeout, this, &Agent::watch);
    }

    bool start()
    {
        QLocalServer::removeServer(HostConfig::controlName());
        m_Control.setSocketOptions(QLocalServer::UserAccessOption);
        if (!m_Control.listen(HostConfig::controlName())) {
            qWarning() << "Can't create the control socket:" << m_Control.errorString();
            return false;
        }

        // A Sunshine of ours may have outlived the previous agent (it was killed
        // by an installer, or crashed). It would look like somebody else's.
        stopOrphan();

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
        m_WatchTimer.start(2000);

        // The desktop's tray may come up later than we do (start at login)
        connect(&m_TrayTimer, &QTimer::timeout, this, &Agent::showTray);
        m_TrayTimer.start(5000);
        showTray();
        return true;
    }

    void shutdown()
    {
        m_Quitting = true;
        // Nobody should take us for a working agent from now on
        m_Control.close();
        m_WatchTimer.stop();
        m_ClipTimer.stop();
        m_TrayTimer.stop();
        m_Tray.hide();
        delete m_Clip;
        m_Clip = nullptr;

        if (m_Sunshine.state() != QProcess::NotRunning) {
            qInfo() << "Stopping Sunshine";
#ifdef Q_OS_WIN32
            // It has no window to close, asking nicely only loses time
            m_Sunshine.kill();
            m_Sunshine.waitForFinished(3000);
#else
            m_Sunshine.terminate();
            if (!m_Sunshine.waitForFinished(5000)) {
                m_Sunshine.kill();
                m_Sunshine.waitForFinished(2000);
            }
#endif
        }
        QFile::remove(pidPath());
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

        if (m_Sunshine.waitForStarted(3000)) {
            QFile pidFile(pidPath());
            if (pidFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                pidFile.write(QByteArray::number(m_Sunshine.processId()));
            }
        }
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
        m_StatePath = id.statePath;
        m_Clip->startServer(HostConfig::clipPort(), id.certPath, id.keyPath, id.statePath);
        connect(m_Clip, &ClipLink::forgetRequested, this, &Agent::onForgetRequested);
        connect(m_Clip, &ClipLink::dropReceived, this, [this](QString directory, int count) {
            qInfo() << "Received" << count << "dropped item(s) into" << directory;
            m_Tray.showMessage("BoxoLight", QString("Получено файлов: %1. Папка: %2").arg(count).arg(directory));
        });
        m_ClipTimer.stop();
    }

    static QString pidPath()
    {
        return HostConfig::hostDir() + "/sunshine.pid";
    }

    // Stops the Sunshine a previous agent started and left behind. Only the
    // process whose id that agent wrote down, and only if it still is Sunshine.
    void stopOrphan()
    {
        QFile pidFile(pidPath());
        if (!pidFile.open(QIODevice::ReadOnly)) {
            return;
        }
        qint64 pid = pidFile.readAll().trimmed().toLongLong();
        pidFile.close();
        QFile::remove(pidPath());
        if (pid <= 0) {
            return;
        }

#ifdef Q_OS_WIN32
        QProcess::execute("taskkill", QStringList() << "/F" << "/PID" << QString::number(pid)
                                                    << "/FI" << "IMAGENAME eq sunshine.exe");
#else
        QFile commandLine(QString("/proc/%1/cmdline").arg(pid));
        if (!commandLine.open(QIODevice::ReadOnly) ||
                !commandLine.readAll().contains(HostConfig::hostDir().toUtf8())) {
            return;
        }
        qInfo() << "Stopping the Sunshine left by the previous agent, pid" << pid;
        ::kill((pid_t)pid, SIGTERM);
#endif
        for (int i = 0; i < 25 && HostConfig::sunshineListening(); i++) {
            QThread::msleep(200);
        }
    }

    QNetworkReply* api(const QByteArray& verb, const QString& path, const QJsonObject& body = QJsonObject())
    {
        QJsonObject credentials = HostConfig::managedCredentials();
        QNetworkRequest request(QUrl(QString("https://127.0.0.1:%1%2").arg(HostConfig::webPort()).arg(path)));
        request.setRawHeader("Authorization", "Basic " + (credentials["user"].toString() + ":" +
                                                          credentials["pass"].toString()).toUtf8().toBase64());
        request.setTransferTimeout(4000);

        QNetworkReply* reply;
        if (verb == "GET") {
            reply = m_Nam.get(request);
        }
        else {
            request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            reply = m_Nam.sendCustomRequest(request, verb, QJsonDocument(body).toJson(QJsonDocument::Compact));
        }
        // It's this very machine and Sunshine's certificate is self-signed
        reply->ignoreSslErrors();
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
        return reply;
    }

    QNetworkReply* unpair(const QString& uuid)
    {
        QJsonObject body;
        body["uuid"] = uuid;
        return api("POST", "/api/clients/unpair", body);
    }

    QNetworkReply* reject(const QString& pairingId)
    {
        QJsonObject body;
        body["pairing_id"] = pairingId;
        return api("DELETE", "/api/pin", body);
    }

    QJsonArray pairedDevices() const
    {
        QFile file(m_StatePath);
        if (m_StatePath.isEmpty() || !file.open(QIODevice::ReadOnly)) {
            return QJsonArray();
        }
        return QJsonDocument::fromJson(file.readAll()).object()
                .value("root").toObject().value("named_devices").toArray();
    }

    // Every couple of seconds
    void watch()
    {
        if (m_Quitting) {
            return;
        }

        if (m_Mode != "managed") {
            // Whoever ran Sunshine here is gone, or it got installed: take over
            if (HostConfig::sunshineListening()) {
                m_Misses = 0;
            }
            else if (++m_Misses >= 5) {
                m_Misses = 0;
                QString path = HostConfig::findSunshine();
                if (!path.isEmpty()) {
                    qInfo() << "Nobody runs Sunshine here anymore, starting ours";
                    m_SunshinePath = path;
                    m_Mode = "managed";
                    m_Error.clear();
                    delete m_Clip;
                    m_Clip = nullptr;
                    startSunshine();
                    m_ClipTimer.start(2000);
                }
            }
            return;
        }

        if (m_Sunshine.state() != QProcess::Running || m_Clip == nullptr) {
            return;
        }

        removeDuplicates();

        if (m_PendingReply.isNull()) {
            QNetworkReply* reply = m_PendingReply = api("GET", "/api/pin");
            connect(reply, &QNetworkReply::finished, this, [this, reply]() {
                if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                    onRequests(QJsonDocument::fromJson(reply->readAll()).object()["pairings"].toArray());
                }
            });
        }
    }

    // Sunshine turns a device away once it has it on the list twice (it was
    // paired again while the old pairing was still there). The newest stays.
    void removeDuplicates()
    {
        QDateTime modified = QFileInfo(m_StatePath).lastModified();
        if (modified == m_StateModified) {
            return;
        }
        m_StateModified = modified;

        QHash<QString, QString> newest;
        QStringList extra;
        const QJsonArray devices = pairedDevices();
        for (const QJsonValue& value : devices) {
            QString cert = value["cert"].toString().trimmed();
            QString uuid = value["uuid"].toString();
            if (cert.isEmpty() || uuid.isEmpty()) {
                continue;
            }
            if (newest.contains(cert)) {
                extra << newest.value(cert);
            }
            newest[cert] = uuid;
        }
        for (const QString& uuid : std::as_const(extra)) {
            qInfo() << "Removing the older pairing of a device paired twice:" << uuid;
            unpair(uuid);
        }
    }

    // The requests to connect that wait for the code
    void onRequests(const QJsonArray& requests)
    {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        QHash<QString, qint64> seen;
        QString newcomer;
        bool anybodyNew = false;
        int waiting = 0;

        for (const QJsonValue& value : requests) {
            QString id = value["id"].toString();
            QString address = value["address"].toString();
            if (id.isEmpty()) {
                continue;
            }

            if (!m_Requests.contains(id)) {
                // The user has just said no to this address, or there are
                // too many already: no questions asked
                if (HostConfig::addressMuted(address) || waiting >= MAX_WAITING) {
                    qInfo() << "Turned away a request to connect from" << address;
                    reject(id);
                    continue;
                }
                qInfo() << "Request to connect from" << address << value["name"].toString();
                newcomer = value["name"].toString();
                anybodyNew = true;
                seen[id] = now;
            }
            else if (now - m_Requests.value(id) > REQUEST_LIFETIME_MS) {
                // Nobody is going to answer it, and it stands in the way
                // of the next attempt of the same device
                qInfo() << "A request to connect from" << address << "expired";
                reject(id);
                continue;
            }
            else {
                seen[id] = m_Requests.value(id);
            }
            waiting++;
        }
        m_Requests = seen;

        if (!anybodyNew) {
            return;
        }

        // Show it to the user, but don't let anybody keep the window jumping
        while (!m_Raises.isEmpty() && now - m_Raises.first() > 10 * 60 * 1000) {
            m_Raises.removeFirst();
        }
        if (m_Raises.size() >= 4 || (!m_Raises.isEmpty() && now - m_Raises.last() < 15000)) {
            return;
        }
        m_Raises.append(now);
        m_Tray.showMessage("BoxoLight", QString("Запрос на подключение: %1").arg(newcomer.isEmpty() ? "устройство" : newcomer));
        HostConfig::openMainWindow();
    }

    // A device is about to pair (again) and asks to clean up after itself
    void onForgetRequested(quint64 id, QByteArray certPem, QString address, bool known)
    {
        QPointer<ClipLink> clip = m_Clip;
        auto left = std::make_shared<int>(1);
        auto finished = [clip, id, left]() {
            if (--*left == 0 && clip) {
                clip->finishForget(id);
            }
        };

        if (m_Mode != "managed" || m_Sunshine.state() != QProcess::Running) {
            finished();
            return;
        }

        if (known) {
            QSslCertificate certificate(certPem);
            const QJsonArray devices = pairedDevices();
            for (const QJsonValue& value : devices) {
                if (QSslCertificate(value["cert"].toString().toUtf8()) == certificate) {
                    qInfo() << "Forgetting the previous pairing of" << value["name"].toString() << "- it pairs again";
                    ++*left;
                    connect(unpair(value["uuid"].toString()), &QNetworkReply::finished, this, finished);
                }
            }
        }

        // Its unanswered requests would make Sunshine refuse the new one
        QString from = HostConfig::plainAddress(address);
        ++*left;
        QNetworkReply* reply = api("GET", "/api/pin");
        connect(reply, &QNetworkReply::finished, this, [this, reply, from, left, finished]() {
            const QJsonArray requests = QJsonDocument::fromJson(reply->readAll()).object()["pairings"].toArray();
            for (const QJsonValue& value : requests) {
                if (HostConfig::plainAddress(value["address"].toString()) == from) {
                    ++*left;
                    m_Requests.remove(value["id"].toString());
                    connect(reject(value["id"].toString()), &QNetworkReply::finished, this, finished);
                }
            }
            finished();
        });

        finished();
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

    enum { MAX_WAITING = 4, REQUEST_LIFETIME_MS = 5 * 60 * 1000 };

    QNetworkAccessManager m_Nam;
    QTimer m_WatchTimer;
    QPointer<QNetworkReply> m_PendingReply;
    QString m_StatePath;
    QDateTime m_StateModified;
    QHash<QString, qint64> m_Requests;
    QVector<qint64> m_Raises;
    int m_Misses = 0;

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
