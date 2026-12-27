#include "hostagent.h"
#include "hostconfig.h"
#include "clipsync.h"
#include "boxotray.h"
#include "hostsecurity.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSet>
#include <QSslCertificate>
#include <QSysInfo>

#include <memory>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSettings>
#include "backend/boxolang.h"
#include "hostjournal.h"
#include "curtain.h"
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QVariantMap>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QProcess>
#include <QScreen>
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

// Where a finished request to the engine keeps what it was answered
const char k_Answer[] = "boxoAnswer";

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
        closeJournal(QString());
        setPrivacy(false);
        // Nobody should take us for a working agent from now on
        m_Control.close();
        m_WatchTimer.stop();
        m_ClipTimer.stop();
        m_TrayTimer.stop();
        m_Tray.hide();
        if (m_Prompt.state() != QProcess::NotRunning) {
            m_Prompt.kill();
            m_Prompt.waitForFinished(1000);
        }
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
        items.append({ Tr("This computer accepts connections"), nullptr });
        items.append({ QString(), nullptr });
        items.append({ Tr("Open BoxoLight"), []() { HostConfig::openMainWindow(); } });
        items.append({ Tr("Stop accepting connections"), []() { QCoreApplication::quit(); } });

        if (m_Tray.show(Tr("BoxoLight — this computer accepts connections"), items)) {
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
        connect(m_Clip, &ClipLink::guestMessage, this, &Agent::onGuestMessage);
        connect(m_Clip, &ClipLink::guestClosed, this, &Agent::onGuestClosed);
        connect(m_Clip, &ClipLink::linkPeer, this, &Agent::onLinkPeer);
        connect(m_Clip, &ClipLink::linkChanged, this, &Agent::onLinkChanged);
        connect(m_Clip, &ClipLink::hostCommand, this, [this](QString command) {
            if (command == "reconnect") {
                // Changing the quality starts the stream again
                m_ReconnectUntil = QDateTime::currentMSecsSinceEpoch() + 30000;
            }
            else if (command == "privacy on") {
                setPrivacy(true);
            }
            else if (command == "privacy off") {
                setPrivacy(false);
            }
        });
        {
            QFile certFile(id.certPath);
            if (certFile.open(QIODevice::ReadOnly)) {
                m_ServerFingerprint = HostSecurity::fingerprint(QSslCertificate(certFile.readAll()));
            }
        }
        publishHostInfo();
        connect(&m_Curtain, &QProcess::finished, this, [this]() {
            // Ended by the person at the computer, or it could not start
            publishHostInfo();
        });
        connect(m_Clip, &ClipLink::dropReceived, this, [this](QString directory, int count) {
            qInfo() << "Received" << count << "dropped item(s) into" << directory;
            m_Tray.showMessage("BoxoLight", QString(Tr("Files received: %1. Folder: %2")).arg(count).arg(directory));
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

    // A request to the engine. Each one is written down when it ends: what
    // was asked, the HTTP status, the error and how long it took (never what
    // was sent: that may be a pairing number). "routine" is for the polls
    // that repeat all the time: those are written down only when they fail or
    // are slow, and a failure that repeats only once.
    //
    // The answer is read here, once, and kept for answer(): a request that
    // failed or ran out of time is closed, and reading it only prints
    // "device not open".
    QNetworkReply* api(const QByteArray& verb, const QString& path, const QJsonObject& body = QJsonObject(),
                       int timeoutMs = 4000, bool routine = false)
    {
        QJsonObject credentials = HostConfig::managedCredentials();
        QNetworkRequest request(QUrl(QString("https://127.0.0.1:%1%2").arg(HostConfig::webPort()).arg(path)));
        request.setRawHeader("Authorization", "Basic " + (credentials["user"].toString() + ":" +
                                                          credentials["pass"].toString()).toUtf8().toBase64());
        request.setTransferTimeout(timeoutMs);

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

        QElapsedTimer clock;
        clock.start();
        QString what = QString::fromLatin1(verb) + " " + path;
        // Connected first, so everybody who waits for the request finds the
        // answer already kept
        connect(reply, &QNetworkReply::finished, this, [this, reply, what, clock, routine]() {
            int status = httpStatus(reply);
            bool failed = reply->error() != QNetworkReply::NoError;
            QByteArray content = !failed && reply->isOpen() ? reply->readAll() : QByteArray();
            reply->setProperty(k_Answer, QVariant(content));

            qint64 ms = clock.elapsed();
            if (routine) {
                if (!failed && status == 200) {
                    m_RoutineFailure.clear();
                    if (ms < 1000) {
                        return;
                    }
                }
                else {
                    QString failure = QString("%1 %2 %3").arg(what).arg(status).arg((int)reply->error());
                    if (failure == m_RoutineFailure) {
                        return;
                    }
                    m_RoutineFailure = failure;
                }
            }

            QString line = QString("Engine: %1 -> HTTP %2, %3 ms").arg(what).arg(status).arg(ms);
            QJsonValue result = QJsonDocument::fromJson(content).object().value("status");
            if (result.isBool()) {
                line += result.toBool() ? ", status true" : ", status false";
            }
            if (failed) {
                line += QString(", error %1 (%2)").arg((int)reply->error()).arg(reply->errorString());
                qWarning().noquote() << line;
            }
            else {
                qInfo().noquote() << line;
            }
        });
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
        return reply;
    }

    static int httpStatus(QNetworkReply* reply)
    {
        return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    }

    // What the engine answered; empty when the request failed. Only for a
    // request that has finished.
    static QJsonObject answer(QNetworkReply* reply)
    {
        return QJsonDocument::fromJson(reply->property(k_Answer).toByteArray()).object();
    }

    // The engine did what it was asked: it answers {"status": true} then
    static bool confirmed(QNetworkReply* reply)
    {
        return reply->error() == QNetworkReply::NoError && httpStatus(reply) == 200 &&
                answer(reply)["status"].toBool();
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

    // The devices paired in the engine, read from its state file. The engine
    // writes that file anew in place on every change, so a read may find it
    // empty or half written. That means "not known", never "nobody is
    // paired": it is read again a few times, and "known" tells whoever must
    // not act on a list that could not be read.
    QJsonArray pairedDevices(bool* known = nullptr) const
    {
        if (known != nullptr) {
            *known = true;
        }
        if (m_StatePath.isEmpty() || !QFileInfo::exists(m_StatePath)) {
            // A fresh engine has no file yet: nobody is paired
            return QJsonArray();
        }
        for (int attempt = 0; attempt < 5; attempt++) {
            if (attempt > 0) {
                QThread::msleep(20);
            }
            QFile file(m_StatePath);
            if (!file.open(QIODevice::ReadOnly)) {
                continue;
            }
            QJsonParseError error;
            QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
            if (error.error != QJsonParseError::NoError || !document.isObject()) {
                continue;
            }
            return document.object().value("root").toObject().value("named_devices").toArray();
        }

        if (known != nullptr) {
            *known = false;
        }
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - m_StateWarned > 60000) {
            m_StateWarned = now;
            qWarning() << "Can't read the engine's list of paired devices:" << m_StatePath;
        }
        return QJsonArray();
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

        cleanSlate();
        removeDuplicates();
        housekeeping();

        if (m_PendingReply.isNull()) {
            QNetworkReply* reply = m_PendingReply = api("GET", "/api/pin", QJsonObject(), 4000, true);
            connect(reply, &QNetworkReply::finished, this, [this, reply]() {
                if (httpStatus(reply) == 200) {
                    onRequests(answer(reply)["pairings"].toArray());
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
        bool known = false;
        const QJsonArray devices = pairedDevices(&known);
        if (!known) {
            // Caught while the engine was writing it: look again next time
            m_StateModified = QDateTime();
            return;
        }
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

    // Pairing requests in the streaming engine. Only a device we have just
    // let in may have one; everybody else is turned away at once.
    void onRequests(const QJsonArray& requests)
    {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (const QJsonValue& value : requests) {
            QString address = HostConfig::plainAddress(value["address"].toString());
            if (m_Expected.value(address) > now) {
                continue;
            }
            QString id = value["id"].toString();
            if (!id.isEmpty() && !m_Rejected.contains(id)) {
                qInfo() << "Turned away a pairing request nobody approved, from" << address;
                m_Rejected.insert(id);
                reject(id);
            }
        }
        if (requests.isEmpty()) {
            m_Rejected.clear();
        }
    }

    // ------------------------------------------------------------------
    // Who gets in
    // ------------------------------------------------------------------

    struct Guest {
        quint64 id = 0;
        QString fingerprint, name, user, address;
        QByteArray certPem;
        QByteArray nonce;
        bool trusted = false;
        bool granted = false;
        bool waiting = false;       // the user is being asked
        bool knowsUs = false;       // paired in the engine, and has kept our certificate
        QString code;               // what the user may tell the one who asks
        QJsonObject device;
        QJsonObject general;
        QStringList methods;
        std::shared_ptr<HostSecurity::Pake> pake;
        QString method;             // what the key exchange in progress checks
        int attemptsLeft = 12;
        qint64 created = 0;
        // What it said when it asked and what we found then, for the log
        int version = 0;
        bool saidPaired = false;
        bool enginePaired = false;
        bool justLetIn = false;
        // Its old pairing is being removed from the engine
        QList<QPointer<QNetworkReply>> unpairing;
    };

    // The number a device pairs with, on its way into the engine
    struct PinJob {
        quint64 guest = 0;
        QString fingerprint, address, name, pin;
        QPointer<QTimer> timer;     // looks for the device's request in the engine
        QString pairing;            // that request, once it is found
        QElapsedTimer clock;
        int tries = 0;
        bool over = false;          // answered, or dropped for a newer number
    };

    void send(quint64 id, const QJsonObject& message, bool close = false)
    {
        if (m_Clip != nullptr) {
            m_Clip->guestSend(id, message, close);
        }
    }

    // --- The journal of connections ---

    QJsonObject journalEntry(const Guest& guest) const
    {
        QJsonObject entry;
        entry["name"] = guest.name;
        entry["user"] = guest.user;
        entry["address"] = HostConfig::plainAddress(guest.address);
        entry["trusted"] = guest.trusted;
        return entry;
    }

    void deny(Guest& guest, const QString& reason, int muteSeconds = 0)
    {
        qInfo() << "Not letting in" << guest.address << guest.name << "-" << reason;
        if (reason == "declined" || reason == "timeout" || reason == "attempts") {
            QJsonObject entry = journalEntry(guest);
            entry["result"] = reason;
            HostJournal::add(HostJournal::incomingPath(), entry);
        }
        if (muteSeconds > 0) {
            HostConfig::muteAddress(guest.address, muteSeconds);
        }
        QJsonObject message;
        message["t"] = "denied";
        message["reason"] = reason;
        quint64 id = guest.id;
        // The guest is removed when the connection is (onGuestClosed)
        send(id, message, true);
    }

    // The engine's own switch of a paired device: one that is off is refused
    // by the engine itself, and switching it off ends its session there.
    // A device is paired once and stays off except while its session lasts.
    static bool deviceEnabled(const QJsonValue& device)
    {
        QJsonValue enabled = device["enabled"];
        return !((enabled.isBool() && !enabled.toBool()) || enabled.toString() == "false");
    }

    QNetworkReply* setEnabled(const QJsonValue& device, bool enabled)
    {
        QJsonObject body;
        body["uuid"] = device["uuid"].toString();
        body["name"] = device["name"].toString();
        body["enabled"] = enabled;
        return api("POST", "/api/clients/update", body);
    }

    // Returns the request (the last one), or null when the device isn't paired
    QNetworkReply* enableCertificate(const QByteArray& certPem, bool enabled)
    {
        QNetworkReply* reply = nullptr;
        QSslCertificate certificate(certPem);
        const QJsonArray devices = pairedDevices();
        for (const QJsonValue& value : devices) {
            if (QSslCertificate(value["cert"].toString().toUtf8()) == certificate &&
                    (deviceEnabled(value) != enabled || enabled)) {
                reply = setEnabled(value, enabled);
            }
        }
        return reply;
    }

    bool certificatePaired(const QByteArray& certPem) const
    {
        QSslCertificate certificate(certPem);
        const QJsonArray devices = pairedDevices();
        for (const QJsonValue& value : devices) {
            if (QSslCertificate(value["cert"].toString().toUtf8()) == certificate) {
                return true;
            }
        }
        return false;
    }

    // Returns the requests, for whoever has to wait until the engine is done
    QList<QPointer<QNetworkReply>> unpairCertificate(const QByteArray& certPem, const QString& why)
    {
        QList<QPointer<QNetworkReply>> replies;
        QSslCertificate certificate(certPem);
        const QJsonArray devices = pairedDevices();
        for (const QJsonValue& value : devices) {
            if (QSslCertificate(value["cert"].toString().toUtf8()) == certificate) {
                qInfo() << "Unpairing" << value["name"].toString() << value["uuid"].toString()
                        << "in the engine:" << why;
                replies.append(unpair(value["uuid"].toString()));
            }
        }
        return replies;
    }

    // The requests to pair that an address has left waiting in the engine:
    // a device that pairs anew has given those up. "list" is the engine's
    // answer to GET /api/pin, taken before the device is told to pair - so
    // the request it makes after that cannot be among them. Returns the
    // cancellations, for whoever has to wait until the engine is done.
    QList<QPointer<QNetworkReply>> cancelRequests(QNetworkReply* list, const QString& address, const QString& fingerprint)
    {
        QList<QPointer<QNetworkReply>> replies;
        if (list->error() != QNetworkReply::NoError || httpStatus(list) != 200) {
            // The engine is busy or away. The number then goes to the newest
            // request there is (onPinRequests), which is right most of the time.
            return replies;
        }

        // Requests are told apart by the address only, and several devices
        // may share one (see onPinRequests): what another device's number
        // has gone to is not ours, and while another device from this
        // address is pairing, nothing may be cancelled.
        QSet<QString> taken;
        bool shared = false;
        for (const std::shared_ptr<PinJob>& job : std::as_const(m_PinJobs)) {
            if (!job->pairing.isEmpty()) {
                taken.insert(job->pairing);
            }
            else if (job->address == address && job->fingerprint != fingerprint) {
                shared = true;
            }
        }
        for (const Guest& other : std::as_const(m_Guests)) {
            // Let in, and still here: its pairing is going on
            if (other.granted && other.address == address && other.fingerprint != fingerprint) {
                shared = true;
            }
        }

        const QJsonArray requests = answer(list)["pairings"].toArray();
        for (const QJsonValue& value : requests) {
            QString id = value["id"].toString();
            if (id.isEmpty() || taken.contains(id) ||
                    HostConfig::plainAddress(value["address"].toString()) != address) {
                continue;
            }
            if (shared) {
                qInfo() << "Pairing: leaving the requests from" << address
                        << "in the engine alone, another device pairs from there";
                break;
            }
            qInfo() << "Pairing: cancelling a request that" << address
                    << "has left in the engine, it pairs anew:" << id.left(8);
            m_Rejected.insert(id);
            replies.append(reject(id));
        }
        return replies;
    }

    // Sends the message once the given requests to the engine have ended, or
    // when the time is up, whichever comes first. "spentMs" is how much of
    // the time has gone already.
    void sendAfter(const QList<QPointer<QNetworkReply>>& replies, int limitMs, quint64 id, const QJsonObject& message,
                   int spentMs = 0)
    {
        auto left = std::make_shared<int>(0);
        auto sent = std::make_shared<bool>(false);
        auto go = [this, id, message, sent]() {
            if (!*sent) {
                *sent = true;
                send(id, message);
            }
        };
        for (const QPointer<QNetworkReply>& reply : replies) {
            if (!reply.isNull() && !reply->isFinished()) {
                ++*left;
                connect(reply.data(), &QNetworkReply::finished, this, [left, go]() {
                    if (--*left == 0) {
                        go();
                    }
                });
            }
        }
        if (*left == 0) {
            go();
            return;
        }
        QTimer::singleShot(qMax(0, limitMs - spentMs), this, [sent, go, limitMs]() {
            if (!*sent) {
                qWarning() << "The engine has not answered in" << limitMs << "ms, not waiting for it any longer";
                go();
            }
        });
    }

    // Wrong codes and passwords: nobody gets to try them all
    bool tooManyWrong(const QString& address)
    {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        while (!m_Wrong.isEmpty() && now - m_Wrong.first().first > 10 * 60 * 1000) {
            m_Wrong.removeFirst();
        }
        int fromAddress = 0;
        for (const auto& wrong : std::as_const(m_Wrong)) {
            fromAddress += wrong.second == address ? 1 : 0;
        }
        return fromAddress >= 18 || m_Wrong.size() >= 60;
    }

    void grant(Guest& guest, const QString& how)
    {
        guest.granted = true;
        guest.waiting = false;
        guest.pake.reset();

        qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_Expected[guest.address] = now + 30000;
        m_Awaiting[guest.fingerprint] = { guest.certPem, now + 60000 };

        // The window with the desktop asks once more ("let in a moment ago"):
        // that is still the same connection
        if (how != "let in a moment ago" && m_SessionFingerprint != guest.fingerprint) {
            QJsonObject entry = journalEntry(guest);
            entry["result"] = "allowed";
            entry["how"] = how;
            m_JournalPending[guest.fingerprint] = HostJournal::add(HostJournal::incomingPath(), entry);
        }

        QString fingerprint = guest.fingerprint, name = guest.name, user = guest.user, address = guest.address;
        HostSecurity::modify([&](QJsonObject& store) {
            QJsonObject devices = store["devices"].toObject();
            QJsonObject device = devices[fingerprint].toObject();
            device["name"] = name;
            device["user"] = user;
            device["address"] = address;
            device["lastSeen"] = (double)now;
            devices[fingerprint] = device;
            store["devices"] = devices;
        });

        if (guest.trusted) {
            // The only sign of a trusted device coming in
            m_Tray.showMessage("BoxoLight", QString(Tr("A trusted device is connecting: %1")).arg(name));
        }

        QJsonObject message;
        message["t"] = "granted";
        // From this version on a second number from the same device is safe
        // here: it replaces the first, and goes into the newest request of
        // the device. The device relies on it when it tries a pairing again.
        message["v"] = 3;
        // Paired before: the engine only has to be told to let it in again.
        // Otherwise the device pairs now, and sends the number for it here.
        QNetworkReply* reply = guest.knowsUs ? enableCertificate(guest.certPem, true) : nullptr;
        bool pair = reply == nullptr;
        message["pair"] = pair;
        qInfo() << "Letting in" << guest.address << guest.name << "-" << how
                << "- v" << guest.version << "paired:" << guest.saidPaired
                << "certificatePaired:" << guest.enginePaired << "justLetIn:" << guest.justLetIn
                << "pair:" << pair;

        quint64 id = guest.id;
        if (pair) {
            // The old pairing has to be gone before the new one is made: the
            // engine refuses a device it has on its list twice. So have the
            // requests to pair that this address has given up (a pairing
            // that hung, a window that was closed). The engine keeps those
            // for minutes, and the number of the new pairing gets here
            // before the device's new request gets to the engine: it would
            // go to one of them. They are cancelled before the device is
            // told to pair. All of this not for long, though: a device that
            // hears nothing takes us for an agent of an old version after
            // 3.5 seconds.
            static const int limitMs = 1500;
            QList<QPointer<QNetworkReply>> unpairing = guest.unpairing;
            guest.unpairing.clear();
            QElapsedTimer clock;
            clock.start();
            QNetworkReply* list = api("GET", "/api/pin", QJsonObject(), limitMs);
            connect(list, &QNetworkReply::finished, this,
                    [this, list, unpairing, clock, id, message, address, fingerprint]() {
                QList<QPointer<QNetworkReply>> pending = unpairing;
                pending.append(cancelRequests(list, address, fingerprint));
                sendAfter(pending, limitMs, id, message, (int)clock.elapsed());
            });
            return;
        }

        QByteArray certPem = guest.certPem;
        connect(reply, &QNetworkReply::finished, this, [this, id, message, certPem, fingerprint, reply]() {
            if (confirmed(reply)) {
                send(id, message);
                return;
            }
            if (!m_Awaiting.contains(fingerprint) && m_SessionFingerprint != fingerprint) {
                // "Disconnect" was pressed here meanwhile, or the settings
                // changed: the access is taken away again, and asking the
                // engine once more would give it back
                qInfo() << "The engine did not confirm that the device is switched on, and it is not"
                        << "let in any more: not asking again";
                send(id, message);
                return;
            }
            // The device is told it needs no pairing, so the engine has to
            // let it in: ask once more before it comes
            qWarning() << "The engine did not confirm that the device is switched on, asking once more";
            QNetworkReply* again = enableCertificate(certPem, true);
            if (again == nullptr) {
                send(id, message);
                return;
            }
            connect(again, &QNetworkReply::finished, this, [this, id, message, again]() {
                if (!confirmed(again)) {
                    qWarning() << "The engine still has not switched the device on: it will be refused there";
                }
                send(id, message);
            });
        });
    }

    void onGuestMessage(quint64 id, QJsonObject message, QByteArray certPem, QString address)
    {
        QString type = message["t"].toString();
        address = HostConfig::plainAddress(address);

        if (type == "auth") {
            if (m_Guests.contains(id)) {
                return;
            }

            QJsonObject reply;
            if (m_Mode != "managed" || m_Sunshine.state() != QProcess::Running) {
                // Not our engine: its own pairing is all there is
                reply["t"] = "legacy";
                send(id, reply, true);
                return;
            }

            Guest guest;
            guest.id = id;
            guest.address = address;
            guest.certPem = certPem;
            guest.fingerprint = HostSecurity::fingerprint(QSslCertificate(certPem));
            guest.name = message["name"].toString().simplified().left(48);
            guest.user = message["user"].toString().simplified().left(48);
            guest.created = QDateTime::currentMSecsSinceEpoch();
            guest.nonce = HostSecurity::randomDigits(24).toLatin1();
            if (guest.name.isEmpty()) {
                guest.name = Tr("Device");
            }

            if (HostConfig::addressMuted(address)) {
                m_Guests[id] = guest;
                deny(m_Guests[id], "muted");
                return;
            }

            QJsonObject store = HostSecurity::load();
            guest.general = store["general"].toObject();
            guest.device = store["devices"].toObject()[guest.fingerprint].toObject();
            guest.trusted = guest.device["trusted"].toBool();

            // What is left of its previous session in the engine. A device
            // that has lost our certificate (or is older than this scheme)
            // pairs anew, the others are only switched off until let in.
            guest.version = message["v"].toInt();
            guest.saidPaired = message["paired"].toBool();
            guest.enginePaired = certificatePaired(certPem);
            guest.knowsUs = guest.version >= 2 && guest.saidPaired && guest.enginePaired;
            bool justLetIn = m_Awaiting.contains(guest.fingerprint) &&
                    m_Awaiting[guest.fingerprint].second > guest.created;
            guest.justLetIn = justLetIn;
            if (!guest.knowsUs) {
                // It starts over. The number of a pairing it has given up
                // must not be typed into the request of the one it makes now.
                stopPinJobs(guest.fingerprint, 0, "the device asks to be let in again");
                guest.unpairing = unpairCertificate(certPem, address + " asks as a device that has no pairing with us (v " +
                                                    QString::number(guest.version) + ", paired: " +
                                                    (guest.saidPaired ? "true" : "false") + ")");
            }
            else if (!justLetIn) {
                enableCertificate(certPem, false);
            }
            if (justLetIn) {
                // Its other window asks: the one that shows the desktop
                m_Guests[id] = guest;
                grant(m_Guests[id], "let in a moment ago");
                return;
            }

            QString policy = guest.device["policy"].toString("general");
            bool lockedOut = tooManyWrong(address);
            if (!lockedOut && !(guest.trusted && policy == "own")) {
                if (!guest.general["password"].toObject().isEmpty()) {
                    guest.methods << "password";
                }
                if (!guest.general["totp"].toString().isEmpty()) {
                    guest.methods << "totp";
                }
            }
            if (!lockedOut && guest.trusted && policy != "none") {
                if (!guest.device["password"].toObject().isEmpty()) {
                    guest.methods << "password-own";
                }
                if (!guest.device["totp"].toString().isEmpty()) {
                    guest.methods << "totp-own";
                }
            }

            m_Guests[id] = guest;
            Guest& stored = m_Guests[id];

            if (stored.trusted && policy == "none") {
                // The one case nobody is asked in: the user has said so for
                // this device. The window still comes up, to tell and to
                // offer the way back.
                grant(stored, "none");
                m_Notice = QJsonObject();
                m_Notice["id"] = "notice";
                m_Notice["notice"] = true;
                m_Notice["name"] = stored.name;
                m_Notice["user"] = stored.user;
                m_Notice["address"] = stored.address;
                m_NoticeUntil = QDateTime::currentMSecsSinceEpoch() + NOTICE_LIFETIME_MS;
                showPrompt();
                return;
            }

            // Everybody else is shown to the user, always: the window with
            // "confirm" and "decline" and the code to tell. A password or an
            // authenticator, where set up, are further ways in, not a way
            // around the window.
            int waiting = 0;
            for (const Guest& other : std::as_const(m_Guests)) {
                waiting += other.waiting ? 1 : 0;
            }
            if (waiting >= 3) {
                deny(stored, "busy");
                return;
            }
            if (!lockedOut) {
                // After too many wrong guesses only the button is left
                stored.code = HostSecurity::randomDigits(6);
                stored.methods.prepend("code");
            }
            stored.waiting = true;
            qInfo() << "Request to connect from" << address << stored.name << stored.user
                    << (stored.trusted ? "(trusted)" : "") << stored.methods;
            showPrompt();

            reply["t"] = "challenge";
            reply["nonce"] = QString::fromLatin1(stored.nonce);
            reply["wait"] = stored.waiting;
            reply["host"] = QSysInfo::machineHostName();
            reply["step"] = (double)HostSecurity::totpStep();
            QJsonArray methods;
            for (const QString& method : std::as_const(stored.methods)) {
                QJsonObject entry;
                entry["id"] = method;
                if (method.startsWith("password")) {
                    QJsonObject password = method == "password" ? stored.general["password"].toObject() :
                                                                  stored.device["password"].toObject();
                    entry["salt"] = password["salt"];
                    entry["iter"] = password["iter"];
                }
                methods.append(entry);
            }
            reply["methods"] = methods;
            send(id, reply);
            return;
        }

        auto it = m_Guests.find(id);
        if (it == m_Guests.end()) {
            return;
        }
        Guest& guest = it.value();

        if (type == "pake" && !guest.granted) {
            QString method = message["method"].toString();
            guest.method = method;
            if (!guest.methods.contains(method)) {
                return;
            }
            if (guest.attemptsLeft <= 0) {
                deny(guest, "attempts", 600);
                return;
            }
            guest.attemptsLeft--;
            // Counted as a wrong guess until it turns out right
            m_Wrong.append({ QDateTime::currentMSecsSinceEpoch(), guest.address });

            QByteArray secret;
            if (method == "code") {
                secret = "code:" + guest.code.toLatin1();
            }
            else if (method == "password") {
                secret = HostSecurity::storedPasswordSecret(guest.general["password"].toObject());
            }
            else if (method == "password-own") {
                secret = HostSecurity::storedPasswordSecret(guest.device["password"].toObject());
            }
            else {
                // The code of the authenticator app for the moment the device names
                qint64 step = (qint64)message["step"].toDouble();
                if (qAbs(step - HostSecurity::totpStep()) <= 1) {
                    secret = HostSecurity::totpCode(method == "totp" ? guest.general["totp"].toString() :
                                                                       guest.device["totp"].toString(), step).toLatin1();
                    secret.prepend("totp:");
                }
            }

            QByteArray context = "BoxoLight auth 1|" + guest.fingerprint.toLatin1() + "|" +
                    m_ServerFingerprint.toLatin1() + "|" + guest.nonce + "|" + method.toLatin1();

            guest.pake = std::make_shared<HostSecurity::Pake>(true);
            QByteArray ours = secret.isEmpty() ? QByteArray() : guest.pake->start(secret);
            if (ours.isEmpty() ||
                    !guest.pake->finish(QByteArray::fromBase64(message["x"].toString().toLatin1()), context)) {
                guest.pake.reset();
                QJsonObject reply;
                reply["t"] = "wrong";
                reply["left"] = guest.attemptsLeft;
                send(id, reply);
                return;
            }

            QJsonObject reply;
            reply["t"] = "pake";
            reply["y"] = QString::fromLatin1(ours.toBase64());
            reply["confirm"] = QString::fromLatin1(guest.pake->confirmation(true).toBase64());
            send(id, reply);
        }
        else if (type == "confirm" && !guest.granted && guest.pake) {
            QByteArray theirs = QByteArray::fromBase64(message["mac"].toString().toLatin1());
            QByteArray expected = guest.pake->confirmation(false);
            guest.pake.reset();
            if (!expected.isEmpty() && theirs == expected) {
                for (int i = m_Wrong.size() - 1; i >= 0; i--) {
                    if (m_Wrong[i].second == guest.address) {
                        m_Wrong.removeAt(i);
                        break;
                    }
                }
                grant(guest, guest.method);
                refreshPrompt();
                return;
            }

            if (guest.attemptsLeft <= 0) {
                deny(guest, "attempts", 600);
                return;
            }
            QJsonObject reply;
            reply["t"] = "wrong";
            reply["left"] = guest.attemptsLeft;
            send(id, reply);
        }
        else if (type == "pin" && guest.granted) {
            // The device has started the engine's own pairing; we type its
            // number in for the user
            startPin(guest, message["pin"].toString());
        }
    }

    // --- The number of the engine's own pairing ---

    // One number per device at a time. A device that sends another one has
    // given the earlier pairing up and started a new one (it does so when a
    // pairing fails or hangs): the earlier number must not reach the new
    // request, and the new number must not wait behind the earlier one.
    void startPin(Guest& guest, const QString& pin)
    {
        stopPinJobs(guest.fingerprint, guest.id, "it sent a new one");

        auto job = std::make_shared<PinJob>();
        job->guest = guest.id;
        job->fingerprint = guest.fingerprint;
        job->address = guest.address;
        job->name = guest.name;
        job->pin = pin;
        job->clock.start();
        job->timer = new QTimer(this);
        m_PinJobs.append(job);
        qInfo() << "Pairing: a number came from" << job->address << job->name
                << "- looking for its request in the engine";

        // Ends by itself, whether the device is still listening or not: it
        // may be pairing all right while the answer just can't reach it
        connect(job->timer, &QTimer::timeout, this, [this, job]() {
            if (job->over) {
                return;
            }
            if (++job->tries > 60) {
                finishPin(job, false, "no request of the device came to the engine");
                return;
            }
            if (!m_PinReply.isNull()) {
                return;
            }
            QNetworkReply* list = m_PinReply = api("GET", "/api/pin", QJsonObject(), 4000, true);
            connect(list, &QNetworkReply::finished, this, [this, list, job]() {
                onPinRequests(job, list);
            });
        });
        job->timer->start(250);
    }

    void onPinRequests(const std::shared_ptr<PinJob>& job, QNetworkReply* list)
    {
        if (job->over || job->timer.isNull() || !job->timer->isActive()) {
            return;
        }
        if (list->error() != QNetworkReply::NoError || httpStatus(list) != 200) {
            // The engine is busy or away: the next round asks again
            return;
        }

        // Requests are told apart by the address only, and several devices
        // may share one: what another device's number has already gone to
        // is not ours, and while another one from this address still looks
        // for its request, nothing may be cancelled.
        QSet<QString> taken;
        bool shared = false;
        for (const std::shared_ptr<PinJob>& other : std::as_const(m_PinJobs)) {
            if (other == job) {
                continue;
            }
            if (!other->pairing.isEmpty()) {
                taken.insert(other->pairing);
            }
            else if (other->address == job->address) {
                shared = true;
            }
        }

        QStringList ids;
        const QJsonArray requests = answer(list)["pairings"].toArray();
        for (const QJsonValue& value : requests) {
            QString id = value["id"].toString();
            if (!id.isEmpty() && !taken.contains(id) &&
                    HostConfig::plainAddress(value["address"].toString()) == job->address) {
                ids << id;
            }
        }
        if (ids.isEmpty()) {
            return;
        }

        // The engine lists the oldest first, and keeps for minutes what a
        // device has asked and given up. The newest request is the one this
        // number was made for; an older one would take the number, fail, and
        // leave the device waiting. So the older ones go.
        int count = ids.size();
        job->pairing = ids.takeLast();
        job->timer->stop();
        job->timer->deleteLater();
        qInfo() << "Pairing: requests from" << job->address << "in the engine:" << count
                << "- the number goes to" << job->pairing.left(8)
                << job->clock.elapsed() << "ms after it came";

        if (shared && !ids.isEmpty()) {
            qInfo() << "Pairing: leaving the other requests alone, another device pairs from" << job->address;
            ids.clear();
        }
        if (ids.isEmpty()) {
            submitPin(job);
            return;
        }

        // The engine serves one request at a time, and checking a number
        // takes it seconds: the older requests are cancelled first
        auto left = std::make_shared<int>(ids.size());
        for (const QString& id : std::as_const(ids)) {
            qInfo() << "Pairing: cancelling an older request from" << job->address << id.left(8);
            m_Rejected.insert(id);
            connect(reject(id), &QNetworkReply::finished, this, [this, job, left]() {
                if (--*left == 0) {
                    submitPin(job);
                }
            });
        }
    }

    void submitPin(const std::shared_ptr<PinJob>& job)
    {
        if (job->over) {
            return;
        }

        QJsonObject body;
        body["pairing_id"] = job->pairing;
        body["pin"] = job->pin;
        body["name"] = job->name;
        // The engine answers only when the device has finished the pairing,
        // and gives it ten seconds for that. The usual four would cut a
        // pairing that goes well off and call it failed.
        QNetworkReply* submit = api("POST", "/api/pin", body, 15000);
        QElapsedTimer clock;
        clock.start();
        connect(submit, &QNetworkReply::finished, this, [this, job, submit, clock]() {
            bool ok = confirmed(submit);
            QString how = QString("the engine answered HTTP %1 in %2 ms").arg(httpStatus(submit)).arg(clock.elapsed());
            if (job->over) {
                qInfo().noquote() << "Pairing: the number that was dropped got its answer too:"
                                  << (ok ? "paired," : "not paired,") << how;
                return;
            }
            finishPin(job, ok, how);
        });
    }

    void finishPin(const std::shared_ptr<PinJob>& which, bool ok, const QString& how)
    {
        // A copy of our own: the caller's goes with the timer it belongs to
        std::shared_ptr<PinJob> job = which;
        if (job->over) {
            return;
        }
        job->over = true;
        m_PinJobs.removeAll(job);
        if (!job->timer.isNull()) {
            job->timer->stop();
            job->timer->deleteLater();
        }

        if (ok) {
            qInfo().noquote() << "Pairing:" << job->address << job->name << "is paired -" << how
                              << "-" << job->clock.elapsed() << "ms after its number came";
        }
        else {
            qWarning().noquote() << "Pairing:" << job->address << job->name << "is not paired -" << how
                                 << "-" << job->clock.elapsed() << "ms after its number came";
        }
        QJsonObject reply;
        reply["t"] = "paired";
        reply["ok"] = ok;
        send(job->guest, reply, true);
    }

    // Drops the numbers of a device that are still on their way. "spare" is
    // the connection that goes on (it has just sent a new number); the others
    // are told that nothing came of theirs, and closed.
    void stopPinJobs(const QString& fingerprint, quint64 spare, const char* why)
    {
        for (int i = m_PinJobs.size() - 1; i >= 0; i--) {
            std::shared_ptr<PinJob> job = m_PinJobs[i];
            if (job->fingerprint != fingerprint) {
                continue;
            }
            m_PinJobs.removeAt(i);
            job->over = true;
            if (!job->timer.isNull()) {
                job->timer->stop();
                job->timer->deleteLater();
            }
            qInfo() << "Pairing: dropped the earlier number of" << job->address << job->name << "-" << why
                    << (job->pairing.isEmpty() ? "(its request had not come to the engine)" :
                                                 "(the engine was checking it)");
            if (job->guest != spare) {
                QJsonObject reply;
                reply["t"] = "paired";
                reply["ok"] = false;
                send(job->guest, reply, true);
            }
        }
    }

    void onGuestClosed(quint64 id)
    {
        auto it = m_Guests.find(id);
        if (it == m_Guests.end()) {
            return;
        }
        bool wasWaiting = it->waiting;
        if (wasWaiting && !m_Quitting) {
            // Gave up before anybody answered
            QJsonObject entry = journalEntry(it.value());
            entry["result"] = "cancelled";
            HostJournal::add(HostJournal::incomingPath(), entry);
        }
        // A number of it that is on its way into the engine goes on (see
        // startPin): it may still be pairing
        m_Guests.erase(it);
        if (wasWaiting) {
            refreshPrompt();
        }
    }

    // --- The small window that asks the user ---

    const Guest* promptGuest() const
    {
        const Guest* oldest = nullptr;
        for (const Guest& guest : m_Guests) {
            if (guest.waiting && (oldest == nullptr || guest.created < oldest->created)) {
                oldest = &guest;
            }
        }
        return oldest;
    }

    void showPrompt()
    {
        if (!qEnvironmentVariableIsEmpty("BOXOLIGHT_NO_PROMPT") || m_Prompt.state() != QProcess::NotRunning) {
            return;
        }
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("QT_QPA_PLATFORM");
        m_Prompt.setProcessEnvironment(environment);
        m_Prompt.setProgram(QCoreApplication::applicationFilePath());
        m_Prompt.setArguments(QStringList() << "--host-prompt");
        m_Prompt.setProcessChannelMode(QProcess::ForwardedChannels);
        m_Prompt.start();
    }

    void refreshPrompt()
    {
        if (promptGuest() != nullptr || QDateTime::currentMSecsSinceEpoch() < m_NoticeUntil) {
            showPrompt();
        }
    }

    QByteArray promptState() const
    {
        QJsonObject state;
        if (const Guest* guest = promptGuest()) {
            state["id"] = QString::number(guest->id);
            state["name"] = guest->name;
            state["user"] = guest->user;
            state["address"] = guest->address;
            state["code"] = guest->code;
            state["left"] = (int)qMax<qint64>(0, (guest->created + REQUEST_LIFETIME_MS -
                                                  QDateTime::currentMSecsSinceEpoch()) / 1000);
            state["trusted"] = guest->trusted;
        }
        else if (QDateTime::currentMSecsSinceEpoch() < m_NoticeUntil) {
            state = m_Notice;
        }
        return QJsonDocument(state).toJson(QJsonDocument::Compact);
    }

    void promptAnswer(quint64 id, bool allow)
    {
        auto it = m_Guests.find(id);
        if (it == m_Guests.end() || !it->waiting) {
            return;
        }
        if (allow) {
            grant(it.value(), "button");
        }
        else {
            // And no more questions from there for a while
            it->waiting = false;
            deny(it.value(), "declined", 600);
        }
    }

    // --- The session ---

    void onLinkPeer(QByteArray certPem, QString address)
    {
        QString fingerprint = HostSecurity::fingerprint(QSslCertificate(certPem));
        QJsonObject device = HostSecurity::load()["devices"].toObject()[fingerprint].toObject();

        m_Awaiting.remove(fingerprint);
        // The device whose session is on comes with one more link (another
        // window of it has started). The older link gives way to this one and
        // is reported as gone in a moment: that is not the end of the session.
        m_LinkReplaced = m_SessionUp && m_SessionFingerprint == fingerprint;
        if (m_LinkReplaced) {
            qInfo() << "Another link of the device whose session is on: the newer one replaces the older";
        }
        if (m_SessionFingerprint != fingerprint && !m_SessionCert.isEmpty()) {
            // Somebody else has taken over
            enableCertificate(m_SessionCert, false);
        }
        if (m_SessionFingerprint != fingerprint || m_SessionSince == 0) {
            closeJournal(QString());
            m_SessionSince = QDateTime::currentMSecsSinceEpoch();

            m_SessionJournal = m_JournalPending.take(fingerprint);
            if (m_SessionJournal.isEmpty()) {
                QJsonObject entry;
                entry["name"] = device["name"].toString(Tr("Device"));
                entry["user"] = device["user"].toString();
                entry["address"] = HostConfig::plainAddress(address);
                entry["trusted"] = device["trusted"].toBool();
                m_SessionJournal = HostJournal::add(HostJournal::incomingPath(), entry);
            }
            qint64 since = m_SessionSince;
            HostJournal::update(HostJournal::incomingPath(), m_SessionJournal, [since](QJsonObject& entry) {
                entry["result"] = "session";
                entry["start"] = (double)since;
            });
        }
        m_SessionFingerprint = fingerprint;
        m_SessionCert = certPem;
        m_SessionUp = true;
        m_SessionInfo = QJsonObject();
        m_SessionInfo["fingerprint"] = fingerprint;
        m_SessionInfo["name"] = device["name"].toString(Tr("Device"));
        m_SessionInfo["user"] = device["user"].toString();
        m_SessionInfo["address"] = HostConfig::plainAddress(address);
        m_SessionInfo["trusted"] = device["trusted"].toBool();
        m_SessionInfo["since"] = (double)m_SessionSince;
        qInfo() << "Session of" << m_SessionInfo["name"].toString() << "is on";
        updateTrayLabel();
        publishHostInfo();
    }

    // A link that takes the place of another one is reported in this order:
    // who it is (onLinkPeer), the old link down, the new link up.
    void onLinkChanged(bool up)
    {
        if (up) {
            m_LinkReplaced = false;
            if (!m_SessionUp && !m_SessionCert.isEmpty()) {
                // The link that went down a moment ago was the one this link
                // has replaced. Without this the session would count as over
                // a few seconds later, and the device would be switched off
                // in the engine with its picture running.
                m_SessionUp = true;
                updateTrayLabel();
            }
            return;
        }

        if (m_LinkReplaced) {
            // The older link of the same device: its session goes on, and
            // the privacy mode with it
            m_LinkReplaced = false;
            return;
        }
        if (m_SessionUp) {
            // Nobody is looking any more: the screen goes back to its owner
            setPrivacy(false);
            m_SessionUp = false;
            m_SessionDown = QDateTime::currentMSecsSinceEpoch();
            updateTrayLabel();
            QTimer::singleShot(SESSION_END_MS + 100, this, [this]() { housekeeping(); });
        }
    }

    // On start nobody is connected, so nobody is paired either. Devices that
    // were paired for good by the versions before 1.2 become trusted ones.
    void cleanSlate()
    {
        if (m_Clean || !QFileInfo::exists(m_StatePath)) {
            return;
        }

        bool readable = false;
        const QJsonArray devices = pairedDevices(&readable);
        if (!readable) {
            // Caught while the engine was writing its list: next time
            return;
        }
        m_Clean = true;

        qint64 now = QDateTime::currentMSecsSinceEpoch();
        HostSecurity::modify([&](QJsonObject& store) {
            if (store["migrated"].toBool()) {
                return;
            }
            QJsonObject known = store["devices"].toObject();
            for (const QJsonValue& value : devices) {
                QString fingerprint = HostSecurity::fingerprint(QSslCertificate(value["cert"].toString().toUtf8()));
                QJsonObject device = known[fingerprint].toObject();
                device["name"] = value["name"].toString();
                device["trusted"] = true;
                device["lastSeen"] = (double)now;
                known[fingerprint] = device;
            }
            store["devices"] = known;
            store["migrated"] = true;
        });
        for (const QJsonValue& value : devices) {
            setEnabled(value, false);
        }
    }

    // --- The privacy mode: the one who is connected hides the screen ---

    bool privacyAllowed() const
    {
        return Curtain::supported() && HostSecurity::load()["general"].toObject()["privacy"].toBool();
    }

    bool privacyOn() const
    {
        return m_Curtain.state() != QProcess::NotRunning;
    }

    // What the one who connects learns about this computer besides the picture
    void publishHostInfo()
    {
        if (m_Clip == nullptr) {
            return;
        }
        QJsonObject info;
        if (QScreen* screen = QGuiApplication::primaryScreen()) {
            QSize pixels = screen->size() * screen->devicePixelRatio();
            info["width"] = pixels.width();
            info["height"] = pixels.height();
        }
        if (privacyAllowed()) {
            info["privacy"] = privacyOn();
        }
        m_Clip->setHostInfo(info);
    }

    void setPrivacy(bool on)
    {
        if (on && !privacyOn()) {
            if (!m_SessionUp || !privacyAllowed()) {
                return;
            }
            QString who = m_SessionInfo["user"].toString();
            if (who.isEmpty()) {
                who = m_SessionInfo["name"].toString();
            }
            qInfo() << "Privacy mode on, asked by" << who;
            m_Curtain.start(QCoreApplication::applicationFilePath(), QStringList() << "--host-curtain" << who);
        }
        else if (!on && privacyOn()) {
            qInfo() << "Privacy mode off";
            m_Curtain.kill();
            m_Curtain.waitForFinished(1500);
        }
        publishHostInfo();
    }

    // Writes down when the session in the journal ended
    void closeJournal(const QString& ended)
    {
        if (m_SessionJournal.isEmpty()) {
            return;
        }
        // The picture stopped when the link went down, not when we noticed
        qint64 end = !m_SessionUp && m_SessionDown > m_SessionSince ? m_SessionDown : QDateTime::currentMSecsSinceEpoch();
        HostJournal::update(HostJournal::incomingPath(), m_SessionJournal, [end, ended](QJsonObject& entry) {
            entry["end"] = (double)end;
            if (!ended.isEmpty()) {
                entry["ended"] = ended;
            }
        });
        m_SessionJournal.clear();
    }

    // "spareAwaited" is for a session that ended by itself; whoever takes the
    // access away (kick, revokeAll) switches the device off in any case
    void endSession(bool spareAwaited = false)
    {
        closeJournal(QString());
        setPrivacy(false);
        if (!m_SessionCert.isEmpty()) {
            auto awaited = m_Awaiting.constFind(m_SessionFingerprint);
            if (spareAwaited && awaited != m_Awaiting.constEnd() &&
                    awaited->second > QDateTime::currentMSecsSinceEpoch()) {
                // The same device has been let in again meanwhile and is on
                // its way: switching it off now would shut the door that has
                // just been opened for it. If it never comes, it is switched
                // off when its time is up (housekeeping).
                qInfo() << "Not switching the device off in the engine: it was let in again and is on its way";
            }
            else {
                enableCertificate(m_SessionCert, false);
            }
            if (m_Clip != nullptr) {
                // The clipboard and the files go with the picture
                m_Clip->dropPeer();
            }
        }
        m_SessionCert.clear();
        m_SessionFingerprint.clear();
        m_SessionInfo = QJsonObject();
        m_SessionSince = 0;
        m_ReconnectUntil = 0;
    }

    // The settings of who may come in have changed, and nobody is connected:
    // whatever access is still held in the engine goes
    // Who is connected, next to the logo in the tray
    void updateTrayLabel()
    {
        QString who;
        if (m_SessionUp) {
            who = m_SessionInfo["user"].toString();
            if (who.isEmpty()) {
                who = m_SessionInfo["name"].toString();
            }
        }
        if (who.isEmpty()) {
            // For the tests: as if somebody of that name were connected
            who = qEnvironmentVariable("BOXOLIGHT_TRAY_LABEL");
        }
        m_Tray.setLabel(who);
    }

    // The button "disconnect" of the security page
    void kick()
    {
        if (!m_SessionCert.isEmpty()) {
            qInfo() << "Session of" << m_SessionInfo["name"].toString() << "ended from here";
            closeJournal("kicked");
            m_SessionUp = false;
            endSession();
        }
        // And whoever was let in and is still on the way
        for (auto it = m_Awaiting.begin(); it != m_Awaiting.end(); ++it) {
            enableCertificate(it->first, false);
        }
        m_Awaiting.clear();
        m_Expected.clear();
    }

    void revokeAll()
    {
        if (m_SessionUp) {
            return;
        }
        qInfo() << "Security settings changed: taking all access in the engine away";
        endSession();
        m_Awaiting.clear();
        m_Expected.clear();
        const QJsonArray devices = pairedDevices();
        for (const QJsonValue& value : devices) {
            if (deviceEnabled(value)) {
                setEnabled(value, false);
            }
        }
    }

    void housekeeping()
    {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        updateTrayLabel();

        // Nobody answered the question
        QList<quint64> expired;
        for (const Guest& guest : std::as_const(m_Guests)) {
            if (guest.waiting && now - guest.created > REQUEST_LIFETIME_MS) {
                expired << guest.id;
            }
        }
        for (quint64 id : std::as_const(expired)) {
            m_Guests[id].waiting = false;
            deny(m_Guests[id], "timeout", 60);
        }

        // Let in, paired, and never showed up
        for (auto it = m_Awaiting.begin(); it != m_Awaiting.end(); ) {
            if (now > it->second) {
                qInfo() << "A device that was let in did not come with its session in time:" << it.key().left(8)
                        << "- switching it off in the engine";
                enableCertificate(it->first, false);
                it = m_Awaiting.erase(it);
            }
            else {
                ++it;
            }
        }

        // The session is over, and with it the access: whoever comes next is
        // asked again, the same device too. Only a stream that said it starts
        // again (another quality) gets the time to do it.
        if (!m_SessionUp && !m_SessionCert.isEmpty() &&
                now - m_SessionDown > SESSION_END_MS && now > m_ReconnectUntil) {
            qInfo() << "Session of" << m_SessionInfo["name"].toString() << "is over";
            endSession(true);
        }

        // Nobody stays switched on in the engine without a reason we know of. This
        // also catches what a failed request to the engine has left behind.
        if (m_Clean && m_Mode == "managed") {
            const QJsonArray devices = pairedDevices();
            for (const QJsonValue& value : devices) {
                QSslCertificate certificate(value["cert"].toString().toUtf8());
                QString fingerprint = HostSecurity::fingerprint(certificate);
                if (deviceEnabled(value) && fingerprint != m_SessionFingerprint && !m_Awaiting.contains(fingerprint)) {
                    qInfo() << "Switching" << value["name"].toString() << "off in the engine: no session of it";
                    setEnabled(value, false);
                }
            }
        }

        for (auto it = m_Expected.begin(); it != m_Expected.end(); ) {
            it = now > it.value() ? m_Expected.erase(it) : std::next(it);
        }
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
            const QJsonArray requests = answer(reply)["pairings"].toArray();
            for (const QJsonValue& value : requests) {
                if (HostConfig::plainAddress(value["address"].toString()) == from) {
                    ++*left;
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
                if (command == "prompt") {
                    socket->write(promptState() + "\n");
                    socket->flush();
                }
                else if (command.startsWith("answer ")) {
                    const QList<QByteArray> parts = command.split(' ');
                    if (parts.size() == 3 && parts[1] == "notice") {
                        // "It connects without a question" was read - or undone
                        m_NoticeUntil = 0;
                        if (parts[2] != "allow") {
                            kick();
                        }
                    }
                    else if (parts.size() == 3) {
                        promptAnswer(parts[1].toULongLong(), parts[2] == "allow");
                    }
                    socket->write("ok\n");
                    socket->flush();
                }
                else if (command == "kick") {
                    kick();
                    socket->write("ok\n");
                    socket->flush();
                }
                else if (command == "privacy") {
                    // The curtain asks whether it is still wanted
                    socket->write(privacyOn() && m_SessionUp ? "on\n" : "off\n");
                    socket->flush();
                }
                else if (command == "language") {
                    // The language was changed in the settings: the menu of
                    // the tray icon is written anew
                    QSettings().sync();
                    if (BoxoLang::apply() && m_Tray.isShown()) {
                        m_Tray.hide();
                        m_TrayAttempts = 0;
                        showTray();
                        updateTrayLabel();
                    }
                    socket->write("ok\n");
                    socket->flush();
                }
                else if (command == "revoke") {
                    revokeAll();
                    publishHostInfo();
                    socket->write("ok\n");
                    socket->flush();
                }
                else if (command == "quit") {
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
                    if (m_SessionUp) {
                        status["session"] = m_SessionInfo;
                    }
                    socket->write(QJsonDocument(status).toJson(QJsonDocument::Compact) + "\n");
                    socket->flush();
                }
            });
        }
    }

    enum { REQUEST_LIFETIME_MS = 2 * 60 * 1000, SESSION_END_MS = 4000, NOTICE_LIFETIME_MS = 12000 };
    QJsonObject m_Notice;
    qint64 m_NoticeUntil = 0;
    qint64 m_ReconnectUntil = 0;

    QHash<quint64, Guest> m_Guests;
    QHash<QString, qint64> m_Expected;                       // address -> until
    QHash<QString, QPair<QByteArray, qint64>> m_Awaiting;    // fingerprint -> certificate, until
    QSet<QString> m_Rejected;
    QVector<QPair<qint64, QString>> m_Wrong;
    QPointer<QNetworkReply> m_PinReply;
    QList<std::shared_ptr<PinJob>> m_PinJobs;                // numbers on their way into the engine
    bool m_LinkReplaced = false;                             // the link about to go down gave way to a newer one
    QString m_RoutineFailure;                                // the last failed poll of the engine that was logged
    mutable qint64 m_StateWarned = 0;
    QProcess m_Prompt;
    QString m_ServerFingerprint;
    bool m_Clean = false;
    QString m_SessionFingerprint;
    QByteArray m_SessionCert;
    QJsonObject m_SessionInfo;
    bool m_SessionUp = false;
    qint64 m_SessionDown = 0;
    QProcess m_Curtain;                         // the privacy mode, while it is on
    QString m_SessionJournal;                   // the entry of the session that is on
    QHash<QString, QString> m_JournalPending;   // fingerprint -> entry of one let in and on the way
    qint64 m_SessionSince = 0;

    QNetworkAccessManager m_Nam;
    QTimer m_WatchTimer;
    QPointer<QNetworkReply> m_PendingReply;
    QString m_StatePath;
    QDateTime m_StateModified;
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

// The small window that asks whether to let somebody in. A program of its
// own (the agent has no windows): it shows what the agent tells and passes
// the answer back.
class PromptBridge : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    Q_INVOKABLE QVariantMap poll()
    {
        return QJsonDocument::fromJson(HostConfig::agentCommand("prompt", 400)).object().toVariantMap();
    }

    Q_INVOKABLE void answer(QString id, bool allow)
    {
        HostConfig::agentCommand("answer " + id.toLatin1() + (allow ? " allow" : " deny"), 1000);
    }
};

static int runPrompt(int argc, char* argv[])
{
    QQuickStyle::setStyle("Material");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_THEME", "Dark");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_ACCENT", "#4FA3E3");
    qputenv("QT_QUICK_CONTROLS_MATERIAL_VARIANT", "Dense");

    QVector<char*> arguments;
    for (int i = 0; i < argc; i++) {
        arguments.append(argv[i]);
    }
#ifdef Q_OS_LINUX
    // Only an X11 window can put itself into the corner of the screen
    static char platformOption[] = "-platform";
    static char platformXcb[] = "xcb";
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM") && !qEnvironmentVariableIsEmpty("DISPLAY")) {
        arguments.append(platformOption);
        arguments.append(platformXcb);
    }
#endif
    arguments.append(nullptr);
    int argumentCount = arguments.size() - 1;

    QGuiApplication app(argumentCount, arguments.data());
    app.setWindowIcon(QIcon(":/res/boxolith.png"));
    BoxoLang::apply();

    PromptBridge bridge;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("bridge", &bridge);
    engine.rootContext()->setContextProperty("promptShot", qEnvironmentVariable("BOXOLIGHT_UI_SHOT"));
    engine.load(QUrl("qrc:/gui/PromptWindow.qml"));
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    // Test hook: a picture of the window
    QString shot = qEnvironmentVariable("BOXOLIGHT_UI_SHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(2500, &app, [&engine, shot]() {
            if (QQuickWindow* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first())) {
                window->grabWindow().save(shot);
            }
            QCoreApplication::quit();
        });
    }
    return app.exec();
}

bool HostAgent::requested(int argc, char* argv[])
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host-agent") == 0 || strcmp(argv[i], "--host-stop") == 0 ||
                strcmp(argv[i], "--host-prompt") == 0 || strcmp(argv[i], "--host-curtain") == 0) {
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

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host-curtain") == 0) {
            return Curtain::run(argc, argv);
        }
        if (strcmp(argv[i], "--host-prompt") == 0) {
            return runPrompt(argc, argv);
        }
    }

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
    BoxoLang::apply();
    HostJournal::closeOpen(HostJournal::incomingPath());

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

#include "hostagent.moc"
