#include "quickconnect.h"
#include "host/hostjournal.h"

#include <QDateTime>
#include <QJsonObject>
#include "computermanager.h"
#include "computerseeker.h"
#include "settings/streamingpreferences.h"
#include "streaming/session.h"
#include "identitymanager.h"
#include "host/boxoshell.h"
#include "host/clipsync.h"
#include "host/hostconfig.h"
#include "host/authclient.h"

#include <QFile>
#include <QTimer>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPair>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include <QTcpSocket>
#include "nvhttp.h"
#include <QtDebug>

#include <utility>

#define SER_LASTADDRESS "boxolastaddress"
#define SER_HOSTS "boxohosts"

#define MAX_REMEMBERED_HOSTS 50

#define COMPUTER_SEEK_TIMEOUT 15000
#define APP_SEEK_TIMEOUT 15000
// A window of a connection that cannot send us notices is waited for blindly
#define HANDOVER_TIMEOUT 20000
// One that can gives its first sign of life within this time (the program
// has to start), and then one at least this often (it sends them every 3 s)
#define HANDOVER_START_TIMEOUT 20000
#define HANDOVER_SILENCE_TIMEOUT 10000

// The pairing the host does by itself is stuck if it gives no result for this long
#define PAIRING_WATCHDOG_TIMEOUT 25000
// A failed one is tried again quietly, but only while the host still lets us
// in without asking its user once more (it does so for a minute)
#define PAIRING_RETRY_WINDOW 45000
#define PAIRING_RETRY_DELAY 1500
#define MAX_PAIRING_RETRIES 2

// Asking a known address for the certificate of whoever answers there
#define PROBE_IDENTITY_TIMEOUT 5000

// The identities of hosts are long; the beginning tells them apart in the log
static QString shortId(const QString& id)
{
    int prefix = (id.startsWith("spki-") || id.startsWith("ca-")) ? id.indexOf('-') + 1 : 0;
    return id.left(prefix + 8);
}

static bool targetOf(const QString& address, NvAddress& target)
{
    QUrl url = QUrl::fromUserInput("moonlight://" + address);
    if (!url.isValid() || url.host().isEmpty()) {
        return false;
    }
    target = NvAddress(url.host(), url.port(DEFAULT_HTTP_PORT));
    return true;
}

static bool lastWord(const QString& what)
{
    // After these a window of a connection has nothing more to tell
    return what == "started" || what == "shown" || what == "failed" || what == "handback";
}

QuickConnect::QuickConnect(QObject* parent)
    : QObject(parent),
      m_State(Idle),
      m_Seeker(nullptr),
      m_PollingStarted(false)
{
    m_Timeout.setSingleShot(true);
    connect(&m_Timeout, &QTimer::timeout, this, &QuickConnect::onTimeout);
    m_PairingWatchdog.setSingleShot(true);
    connect(&m_PairingWatchdog, &QTimer::timeout, this, &QuickConnect::onPairingWatchdog);
    m_RetryTimer.setSingleShot(true);
    connect(&m_RetryTimer, &QTimer::timeout, this, [this]() {
        // The quiet retry of a pairing: the host is asked from the start
        if (m_State == Connecting && m_Computer && m_Seeker == nullptr) {
            beginPairing();
        }
    });
    loadHosts();

    // For the tests: the clicks of a person come from a file ("cancel",
    // "connect 192.168.1.10")
    QString script = qEnvironmentVariable("BOXOLIGHT_QC_SCRIPT");
    if (!script.isEmpty() && !BoxoShell::sessionMode()) {
        QTimer* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this, script]() {
            QFile file(script);
            if (!file.open(QIODevice::ReadOnly)) {
                return;
            }
            QStringList words = QString::fromUtf8(file.readAll()).simplified().split(' ');
            file.close();
            file.remove();
            qInfo() << "QuickConnect: scripted" << words;
            if (words.value(0) == "cancel") {
                cancel();
            }
            else if (words.value(0) == "connect" && words.size() == 2 && m_Manager != nullptr) {
                connectTo(m_Manager, words[1]);
            }
        });
        timer->start(200);
    }
}

void QuickConnect::loadHosts()
{
    m_Hosts.clear();

    QSettings settings;
    settings.sync();
    m_LoadedHosts = settings.value(SER_HOSTS).toByteArray();
    const QJsonArray array = QJsonDocument::fromJson(m_LoadedHosts).array();
    for (const QJsonValue& value : array) {
        QVariantMap host = value.toObject().toVariantMap();
        if (!host.value("address").toString().isEmpty()) {
            m_Hosts.append(host);
        }
    }
}

void QuickConnect::saveHosts()
{
    m_LoadedHosts = QJsonDocument(QJsonArray::fromVariantList(m_Hosts)).toJson(QJsonDocument::Compact);
    QSettings settings;
    settings.setValue(SER_HOSTS, m_LoadedHosts);
    settings.sync();
    emit hostsChanged();
}

QVariantList QuickConnect::hosts() const
{
    QVariantList result;
    for (const QVariant& value : m_Hosts) {
        QVariantMap host = value.toMap();
        QString alias = host.value("alias").toString();
        host["alias"] = alias;
        host["title"] = alias.isEmpty() ? host.value("name").toString() : alias;
        host["online"] = m_Online.value(host.value("address").toString(), 0);
        result.append(host);
    }
    return result;
}

void QuickConnect::renameHost(QString address, QString alias)
{
    loadHosts();
    for (int i = 0; i < m_Hosts.size(); i++) {
        QVariantMap host = m_Hosts[i].toMap();
        if (host.value("address").toString() == address) {
            host["alias"] = alias.trimmed();
            m_Hosts[i] = host;
            saveHosts();
            return;
        }
    }
}

void QuickConnect::refreshHosts()
{
    QSettings settings;
    settings.sync();
    if (settings.value(SER_HOSTS).toByteArray() != m_LoadedHosts) {
        loadHosts();
        emit hostsChanged();
    }

    for (const QVariant& value : std::as_const(m_Hosts)) {
        QString address = value.toMap().value("address").toString();
        QUrl url("boxolight://" + address);
        if (url.host().isEmpty()) {
            continue;
        }

        // Whoever accepts connections on the port of the host is good enough
        QTcpSocket* socket = new QTcpSocket(this);
        QTimer* timer = new QTimer(socket);
        timer->setSingleShot(true);

        auto done = [this, socket, address](bool online) {
            int state = online ? 1 : 2;
            if (m_Online.value(address, 0) != state) {
                m_Online[address] = state;
                emit hostsChanged();
            }
            socket->disconnect(this);
            socket->abort();
            socket->deleteLater();
        };

        connect(socket, &QTcpSocket::connected, this, [done]() { done(true); });
        connect(socket, &QTcpSocket::errorOccurred, this, [done](QAbstractSocket::SocketError) { done(false); });
        connect(timer, &QTimer::timeout, this, [done]() { done(false); });
        timer->start(2500);
        socket->connectToHost(url.host(), url.port(47989));
    }
}

void QuickConnect::rememberHost(QString address, QString name)
{
    // The main window may have renamed or starred hosts meanwhile
    loadHosts();

    QVariantMap host;
    host["favorite"] = false;

    for (int i = 0; i < m_Hosts.size(); i++) {
        if (m_Hosts[i].toMap().value("address").toString().compare(address, Qt::CaseInsensitive) == 0) {
            host = m_Hosts.takeAt(i).toMap();
            break;
        }
    }

    host["address"] = address;
    host["name"] = name.isEmpty() ? address : name;
    host["lastUsed"] = QDateTime::currentMSecsSinceEpoch();

    // Most recent first
    m_Hosts.prepend(host);

    // Forget the oldest hosts that aren't favorites
    for (int i = m_Hosts.size() - 1; i >= 0 && m_Hosts.size() > MAX_REMEMBERED_HOSTS; i--) {
        if (!m_Hosts[i].toMap().value("favorite").toBool()) {
            m_Hosts.removeAt(i);
        }
    }

    saveHosts();
}

void QuickConnect::setFavorite(QString address, bool favorite)
{
    loadHosts();
    for (int i = 0; i < m_Hosts.size(); i++) {
        QVariantMap host = m_Hosts[i].toMap();
        if (host.value("address").toString() == address) {
            host["favorite"] = favorite;
            m_Hosts[i] = host;
            saveHosts();
            return;
        }
    }
}

void QuickConnect::removeHost(QString address)
{
    loadHosts();
    for (int i = 0; i < m_Hosts.size(); i++) {
        if (m_Hosts[i].toMap().value("address").toString() == address) {
            m_Hosts.removeAt(i);
            saveHosts();
            return;
        }
    }
}

QString QuickConnect::lastAddress() const
{
    return QSettings().value(SER_LASTADDRESS).toString();
}

void QuickConnect::setState(State state)
{
    bool changed = m_State != state;
    m_State = state;
    // The number of a pairing is a secret: the log says only whether there is one
    qInfo() << "QuickConnect:" << state << m_HostName << m_ErrorText
            << QString(state == Pairing && !m_Pin.isEmpty() ? "number set" : "")
            << m_AuthKinds << m_AuthWait << m_AuthError << m_SilentPairing;
    emit stateChanged();

    if (changed && m_Unwatched &&
            (state == Failed || state == Authorizing || (state == Pairing && !m_SilentPairing))) {
        // An error to read or a question to answer, after the connection
        // had gone to a window of its own: this window may be in the tray
        // or on another page by now, and that other window is gone or
        // stays out of sight.
        emit attentionNeeded();
    }
}

void QuickConnect::stopSeeking()
{
    if (m_Seeker != nullptr) {
        m_Seeker->disconnect(this);
        // It lives until the event loop comes round. What is already on its
        // way to it (the host has answered, its time is up) must not make it
        // stop the polling once more: whoever drops it has done that, and a
        // second stop would leave the count of the polling below zero - no
        // host would ever be found again.
        if (m_Manager) {
            m_Manager->disconnect(m_Seeker);
        }
        const auto timers = m_Seeker->findChildren<QTimer*>();
        for (QTimer* timer : timers) {
            timer->stop();
        }
        m_Seeker->deleteLater();
        m_Seeker = nullptr;
    }
}

void QuickConnect::stopAppPolling()
{
    if (m_PollingStarted) {
        m_PollingStarted = false;
        if (m_Manager) {
            m_Manager->stopPollingAsync();
        }
    }
}

void QuickConnect::fail(QString text)
{
    // The polling is ours to stop only while the seeker is still looking:
    // once it has found the host (or given up) it has stopped it itself,
    // though the state stays Connecting while the host is asked to let us in.
    bool seekerActive = m_Seeker != nullptr;

    m_Timeout.stop();
    m_PairingWatchdog.stop();
    m_RetryTimer.stop();
    stopSeeking();
    stopAppPolling();

    if (seekerActive && m_Manager) {
        // The seeker started polling and will not stop it on its own now
        m_Manager->stopPollingAsync();
    }

    if (!m_Address.isEmpty()) {
        QJsonObject entry;
        entry["name"] = m_HostName.isEmpty() ? m_Address : m_HostName;
        entry["address"] = m_Address;
        entry["result"] = "failed";
        entry["text"] = text.section('\n', 0, 0);
        QString detail = m_PairDetail.section('\n', 0, 0).left(300);
        if (!detail.isEmpty() && detail != entry["text"].toString()) {
            // What the pairing itself ended with: the text above is the same
            // for all the ways it can fail
            entry["detail"] = detail;
        }
        HostJournal::add(HostJournal::outgoingPath(), entry);
    }

    m_PairDetail.clear();
    m_Computer.reset();
    m_HandedOver = false;
    m_HandoverId.clear();
    m_HandoverLost = false;
    m_Attempt++;
    dropAuth();
    m_ErrorText = text;
    setState(Failed);
}

void QuickConnect::cancel()
{
    if (m_State == Idle) {
        return;
    }

    // See fail()
    bool seekerActive = m_Seeker != nullptr;

    if (m_State == Starting && m_HandedOver && !m_HandoverId.isEmpty()) {
        if (m_HandoverCommitted) {
            // Too late to stop that window: the desktop is opening. It is
            // remembered in case it has an error to tell after all.
            qInfo() << "QuickConnect: cancelled, but session" << m_HandoverId << "cannot be stopped any more";
            detachHandover();
        }
        else {
            // It asks every few seconds whether it is still waited for
            qInfo() << "QuickConnect: cancelled, session" << m_HandoverId << "will be told to stop";
            tellToStop(m_HandoverId);
        }
    }

    if (m_State == Pairing && m_SilentPairing) {
        // Nobody is going to type that number in by hand: the next attempt
        // starts a pairing of its own instead of waiting for this one
        m_PendingPairComputer.reset();
        m_PendingPairPin.clear();
    }

    m_Timeout.stop();
    m_PairingWatchdog.stop();
    m_RetryTimer.stop();
    stopSeeking();
    stopAppPolling();

    if (seekerActive && m_Manager) {
        m_Manager->stopPollingAsync();
    }

    m_PairDetail.clear();
    m_Computer.reset();
    m_HandedOver = false;
    m_HandoverId.clear();
    m_HandoverLost = false;
    m_Attempt++;
    dropAuth();
    m_ErrorText.clear();
    m_Pin.clear();
    setState(Idle);
}

void QuickConnect::dropAuth()
{
    if (m_Auth != nullptr) {
        m_Auth->disconnect(this);
        m_Auth->deleteLater();
        m_Auth = nullptr;
    }
    m_AuthKinds.clear();
    m_AuthWait = false;
    m_AuthError.clear();
    m_SilentPairing = false;
}

void QuickConnect::submitAuth(QString kind, QString text)
{
    if (m_State == Authorizing && m_Auth != nullptr && !text.trimmed().isEmpty()) {
        m_AuthError.clear();
        emit stateChanged();
        m_Auth->submit(kind, text);
    }
}

// A window of a connection that must not go on: it is told so when it calls
void QuickConnect::tellToStop(QString id)
{
    m_StoppedIds.append(id);
    while (m_StoppedIds.size() > 8) {
        m_StoppedIds.removeFirst();
    }
}

// Stops waiting for the window of the connection, but remembers it: it has
// not said how it ended
void QuickConnect::detachHandover()
{
    m_DetachedId = m_HandoverId;
    m_DetachedAddress = m_Address;
    m_DetachedCommitted = m_HandoverCommitted;
    m_DetachedSeen = m_HandoverSeen;
    m_HandoverId.clear();
    m_HandedOver = false;
}

// The window of the connection has taken over: this one is free again
void QuickConnect::endHandover()
{
    m_Timeout.stop();
    m_HandedOver = false;
    m_HandoverId.clear();
    m_HandoverLost = false;
    m_Attempt++;
    m_ErrorText.clear();
    m_Pin.clear();
    setState(Idle);
}

// The window of the connection could not open the desktop and has gone away
// without showing itself: what it had to say is said here
void QuickConnect::showSessionError(QString text)
{
    // Nobody saw it happen (see setState)
    m_Unwatched = true;
    m_Timeout.stop();
    m_HandedOver = false;
    m_HandoverId.clear();
    m_HandoverLost = false;
    m_Attempt++;

    // No entry in the journal: that window has written one
    text = text.trimmed();
    while (text.contains("\n\n")) {
        text.replace("\n\n", "\n");
    }
    m_ErrorText = text.isEmpty() ?
                tr("The other computer allowed the connection, but it could not be opened. Try again.") : text;
    setState(Failed);
}

QString QuickConnect::sessionNotice(QString id, QString what, QString text)
{
    if (id.isEmpty()) {
        // A window that signs nothing: one of a version before 1.7.2, or one
        // started by hand. All it can tell is that it has taken over, with
        // the picture or with a window of its own. The window we wait for
        // signs what it says when we have given it a name - then this is
        // somebody else's, and nothing to us.
        if (m_State == Starting && m_HandedOver && m_HandoverId.isEmpty()) {
            endHandover();
        }
        return "ok";
    }

    if (m_StoppedIds.contains(id)) {
        qInfo() << "QuickConnect: session" << id << "says" << what << "- it was cancelled here";
        if (lastWord(what)) {
            m_StoppedIds.removeAll(id);
        }
        return "stop";
    }

    if (id == m_DetachedId) {
        qInfo() << "QuickConnect: session" << id << "(not waited for any more) says" << what;
        m_DetachedSeen.start();

        if (m_State == Failed && m_HandoverLost) {
            // It is alive after all, the silence was a long pause. Wait for
            // it again - and listen to what it says, below.
            m_HandoverId = m_DetachedId;
            m_HandoverCommitted = m_DetachedCommitted;
            m_HandoverSeen.start();
            m_DetachedId.clear();
            m_HandoverLost = false;
            m_HandedOver = true;
            m_ErrorText.clear();
            setState(Starting);
        }
        else if (what == "failed" && m_State == Idle) {
            // Nothing else is going on here, so its error is shown here
            m_DetachedId.clear();
            showSessionError(text);
            return "ok";
        }
        else {
            if (!m_DetachedCommitted && !lastWord(what) && m_State == Starting && m_HandedOver &&
                    m_DetachedAddress.compare(m_Address, Qt::CaseInsensitive) == 0) {
                // It was given up as silent, the user asked again, and
                // another window is opening this very desktop by now. Two of
                // them would fight over the host: this one, which has not
                // begun to open it, stops.
                qInfo() << "QuickConnect: session" << id << "is told to stop -" << m_HandoverId
                        << "is opening" << m_Address << "instead of it";
                tellToStop(id);
                m_DetachedId.clear();
                return "stop";
            }
            if (what == "launching") {
                m_DetachedCommitted = true;
            }
            if (!lastWord(what)) {
                return "ok";
            }
            m_DetachedId.clear();
            // We are busy with something else: its errors are its own to show
            return (what == "failed" || what == "handback") ? "unknown" : "ok";
        }
    }

    if (m_State != Starting || !m_HandedOver || id != m_HandoverId) {
        qInfo() << "QuickConnect: session" << id << "says" << what << "- not one we wait for";
        return "unknown";
    }

    qInfo() << "QuickConnect: session" << id << "says" << what << "-" << m_HandoverSeen.elapsed() << "ms after the previous notice";
    m_HandoverSeen.start();

    if (what == "started" || what == "shown") {
        // The desktop is there - or that window has come out to speak for itself
        endHandover();
    }
    else if (what == "failed") {
        showSessionError(text);
    }
    else if (what == "handback") {
        // The host did not let that window in: what we arranged with the
        // host has not held. That window has gone; ask the host once more
        // (it lets in without questions for a minute) and open a new one.
        m_Timeout.stop();
        m_HandedOver = false;
        m_HandoverId.clear();
        if (m_Bounces >= 1 || m_Manager.isNull()) {
            fail(tr("The other computer allowed the connection, but it could not be opened. Try again."));
        }
        else {
            m_Bounces++;
            beginConnecting(m_Address);
        }
    }
    else {
        // "alive", "launching", and whatever a later version may tell
        if (what == "launching" && !m_HandoverCommitted) {
            m_HandoverCommitted = true;
            // Cancel has nothing to stop any more (see cancellable)
            emit stateChanged();
        }
        m_Timeout.start(HANDOVER_SILENCE_TIMEOUT);
    }
    return "ok";
}

void QuickConnect::connectTo(ComputerManager* manager, QString address)
{
    address = address.trimmed();
    if (manager == nullptr || address.isEmpty() || (m_State != Idle && m_State != Failed)) {
        return;
    }

    if (m_Manager != manager) {
        m_Manager = manager;
        connect(manager, &ComputerManager::computerStateChanged,
                this, &QuickConnect::onComputerUpdated);
        connect(manager, &ComputerManager::computerAddCompleted,
                this, &QuickConnect::onComputerAddCompleted);
        connect(manager, &ComputerManager::pairingCompleted,
                this, &QuickConnect::onPairingCompleted);
    }

    QSettings().setValue(SER_LASTADDRESS, address);

    // The user asks. The window of the connection may give it back once.
    m_Bounces = 0;
    m_Unwatched = false;
    beginConnecting(address);
}

void QuickConnect::beginConnecting(QString address)
{
    m_Timeout.stop();
    m_PairingWatchdog.stop();
    m_RetryTimer.stop();

    m_Address = address;
    m_HostName = address;
    m_HostAddress = address;
    m_ErrorText.clear();
    m_Pin.clear();
    m_Computer.reset();
    m_HandedOver = false;
    m_HandoverId.clear();
    m_HandoverLost = false;
    m_PairRetries = 0;
    m_FirstGrant.invalidate();
    m_HostVersion = 0;
    m_PairDetail.clear();
    m_ConnectTimer.start();
    m_Attempt++;
    dropAuth();

    QString knownId = "nobody";
    bool hasCertificate = false;
    NvAddress target;
    if (targetOf(address, target)) {
        const auto hosts = knownHostsAt(target);
        for (const QSharedPointer<NvComputer>& computer : hosts) {
            QReadLocker lock(&computer->lock);
            knownId = shortId(computer->serverId.isEmpty() ? computer->uuid : computer->serverId);
            hasCertificate = hasCertificate || !computer->serverCert.isNull();
        }
    }
    qInfo().noquote() << "QuickConnect: connecting to" << address
                      << "- known as" << knownId
                      << "- certificate:" << (hasCertificate ? "yes" : "no")
                      << "- role:" << (BoxoShell::sessionMode() ? "session" : "main")
                      << "- session id:" << (BoxoShell::sessionId().isEmpty() ? QString("none") : BoxoShell::sessionId())
                      << "- bounce:" << m_Bounces;

    setState(Connecting);

    startSeeking();
    probeKnownHost();
}

void QuickConnect::startSeeking()
{
    // The seeker adds the host if we don't know it yet (and wakes it if we do)
    m_Seeker = new ComputerSeeker(m_Manager, m_Address, this);
    connect(m_Seeker, &ComputerSeeker::computerFound, this, &QuickConnect::onComputerFound);
    connect(m_Seeker, &ComputerSeeker::errorTimeout, this, &QuickConnect::onTimeout);
    m_Seeker->start(COMPUTER_SEEK_TIMEOUT);
}

QVector<QSharedPointer<NvComputer>> QuickConnect::knownHostsAt(const NvAddress& target) const
{
    QVector<QSharedPointer<NvComputer>> found;
    if (m_Manager.isNull()) {
        return found;
    }

    const auto computers = m_Manager->getComputers();
    for (const QSharedPointer<NvComputer>& computer : computers) {
        const auto addresses = computer->uniqueAddresses();
        for (const NvAddress& known : addresses) {
            if (known.address().compare(target.address(), Qt::CaseInsensitive) == 0 &&
                    known.port() == target.port()) {
                found.append(computer);
                break;
            }
        }
    }
    return found;
}

// An address we have connected to before may belong to a different host now:
// Sunshine was reinstalled there, or BoxoLight started its own Sunshine in
// place of the one that ran as a service. The host we remember never answers
// then, because whoever answers has another identity. Ask the address who it
// is, and if it's somebody new, forget the old host and start from scratch.
//
// Forgetting a host throws away its certificate, and the host has to pair
// with us anew. So it is done only when it is proven that somebody else
// answers there - never because the host we remember is slow to show up.
void QuickConnect::probeKnownHost()
{
    if (BoxoShell::sessionMode()) {
        // The main window has looked a moment ago, before it started this one
        return;
    }

    NvAddress target;
    if (!targetOf(m_Address, target)) {
        return;
    }

    // Everybody we remember at this address: the identifier of old (what a
    // host calls itself) and the identity proven by its certificate. Hosts
    // added by the versions of today have the latter in both places.
    QVector<QPair<QString, QString>> known;
    bool needsProof = false;
    const auto hosts = knownHostsAt(target);
    for (const QSharedPointer<NvComputer>& computer : hosts) {
        QReadLocker lock(&computer->lock);
        known.append(qMakePair(computer->uuid, computer->serverId));
        needsProof = needsProof || !computer->serverId.isEmpty();
    }
    if (known.isEmpty()) {
        return;
    }

    QPointer<QuickConnect> self(this);
    QString address = m_Address;
    quint64 attempt = m_Attempt;
    QThreadPool::globalInstance()->start([self, address, target, known, needsProof, attempt]() {
        QElapsedTimer timer;
        timer.start();

        QString answeredUuid;
        QString provenId;
        try {
            NvHTTP http(target, 0, QSslCertificate(), false);
            answeredUuid = NvHTTP::getXmlString(http.getServerInfo(NvHTTP::NVLL_NONE), "uniqueid");
            if (needsProof && !answeredUuid.isEmpty()) {
                // The plain answer has told the port to ask for the certificate at
                provenId = ComputerManager::verifiedServerIdAt(target, http.httpsPort(), PROBE_IDENTITY_TIMEOUT);
            }
        } catch (...) {
            // Nobody there. The regular flow reports that.
        }
        qint64 took = timer.elapsed();

        QMetaObject::invokeMethod(qApp, [self, address, target, known, answeredUuid, provenId, attempt, took]() {
            if (self.isNull()) {
                return;
            }

            qInfo().noquote() << "QuickConnect: the probe of" << address << "took" << took << "ms -"
                              << (answeredUuid.isEmpty() ? "no answer" : "somebody answers")
                              << "- proven identity:" << (provenId.isEmpty() ? QString("none") : shortId(provenId));

            if (self->m_State != Connecting || self->m_Attempt != attempt ||
                    self->m_Manager.isNull() || self->m_Seeker == nullptr || answeredUuid.isEmpty()) {
                return;
            }

            QString reason;
            for (const QPair<QString, QString>& host : known) {
                const QString& uuid = host.first;
                const QString& serverId = host.second;
                bool oldUuid = !uuid.startsWith("spki-", Qt::CaseInsensitive) &&
                               !uuid.startsWith("ca-", Qt::CaseInsensitive);

                if (!serverId.isEmpty() && !provenId.isEmpty()) {
                    if (serverId == provenId) {
                        // It is the host we remember
                        return;
                    }
                    reason = "its certificate is of " + shortId(provenId) + ", we remember " + shortId(serverId);
                }
                else if (oldUuid) {
                    // Whoever answers a plain question can be compared with
                    // the identifiers of old only
                    if (uuid.compare(answeredUuid, Qt::CaseInsensitive) == 0) {
                        return;
                    }
                    reason = "it calls itself " + shortId(answeredUuid) + ", we remember " + shortId(uuid);
                }
                else {
                    // Its certificate could not be seen, so nothing is
                    // proven. The seeker goes on looking, and "does not
                    // answer" is told if that is how it ends.
                    return;
                }
            }

            self->forgetAndSeekAgain(target, reason);
        }, Qt::QueuedConnection);
    });
}

void QuickConnect::forgetAndSeekAgain(NvAddress target, QString reason)
{
    if (m_State != Connecting || m_Manager.isNull() || m_Seeker == nullptr) {
        return;
    }

    qInfo().noquote() << "QuickConnect: another host answers at" << m_Address
                      << "- forgetting the old one:" << reason;

    stopSeeking();
    // The seeker we have just dropped was polling
    m_Manager->stopPollingAsync();
    const auto hosts = knownHostsAt(target);
    for (const QSharedPointer<NvComputer>& computer : hosts) {
        m_Manager->deleteHost(computer);
    }
    startSeeking();
}

void QuickConnect::onComputerAddCompleted(QVariant success, QVariant detectedPortBlocking)
{
    if (m_State != Connecting || success.toBool()) {
        return;
    }

    QString text = tr("Could not connect to %1.").arg(m_Address) + "\n" +
                   tr("Check the address and make sure that This computer is turned on in BoxoLight on the other computer.");
    if (detectedPortBlocking.toBool()) {
        text += "\n" + tr("It looks like your network blocks the ports that are needed.");
    }
    fail(text);
}

void QuickConnect::onComputerFound(QSharedPointer<NvComputer> computer)
{
    // The seeker has already stopped its polling
    stopSeeking();

    if (m_State != Connecting) {
        return;
    }

    m_Computer = computer;

    NvComputer::PairState pairState;
    bool hasCertificate;
    {
        QReadLocker lock(&computer->lock);
        m_HostName = computer->name;
        m_HostAddress = computer->activeAddress.address();
        pairState = computer->pairState;
        hasCertificate = !computer->serverCert.isNull();
    }

    qInfo() << "QuickConnect: found" << m_HostName << "in" << m_ConnectTimer.elapsed() << "ms -"
            << (pairState == NvComputer::PS_PAIRED ? "it lets us in" : "it does not let us in")
            << "- certificate:" << (hasCertificate ? "yes" : "no");

    if (pairState == NvComputer::PS_PAIRED) {
        beginLaunch();
    }
    else if (BoxoShell::sessionMode() && handBack()) {
        // This window is on its way out
    }
    else {
        beginPairing();
    }
}

// A window of a connection does not ask the host to let it in: the main
// window has done that a moment ago. If the host does not let us in anyway,
// what was arranged has not held, and it is for the main window to arrange it
// again (and to show what comes of it). False: there is no main window to
// give it back to, so this one goes on by itself, as it always did.
bool QuickConnect::handBack()
{
    if (!BoxoShell::notifyMain("handback")) {
        return false;
    }

    qInfo() << "QuickConnect: the host does not let this window in - given back to the main window";

    m_Computer.reset();
    m_Attempt++;
    dropAuth();
    m_ErrorText.clear();
    m_Pin.clear();
    // Idle makes this window go away (see ConnectView)
    setState(Idle);
    return true;
}

void QuickConnect::beginPairing()
{
    if (m_PendingPairComputer == m_Computer && !m_PendingPairPin.isEmpty()) {
        // The host is still waiting for the PIN of the attempt we started earlier
        m_Pin = m_PendingPairPin;
        setState(Pairing);
        return;
    }

    // Ask the BoxoLight on the host to let us in. It asks its user, or wants
    // the code from its screen, a password or an authenticator code - or
    // just opens the door to a trusted device.
    NvAddress address;
    {
        QReadLocker lock(&m_Computer->lock);
        address = m_Computer->activeAddress;
    }

    dropAuth();
    m_Auth = new AuthClient(this);

    connect(m_Auth, &AuthClient::legacy, this, [this]() {
        // A plain Sunshine, or a BoxoLight before 1.2: the code is shown here
        if (m_State == Connecting && m_Computer) {
            dropAuth();
            if (m_PairRetries > 0) {
                // The host was there a moment ago and did the pairing by
                // itself. A code nobody is going to type would not help.
                failSilentPairing();
                return;
            }
            legacyPairing();
        }
    });
    connect(m_Auth, &AuthClient::challenged, this, [this]() {
        if (m_State == Connecting || m_State == Authorizing) {
            m_AuthKinds = m_Auth->kinds();
            m_AuthWait = m_Auth->waitsForUser();
            setState(Authorizing);

            // For the tests: what a person would type comes from a file ("code 123456")
            QString script = qEnvironmentVariable("BOXOLIGHT_AUTH_FILE");
            if (!script.isEmpty() && m_Auth->findChild<QTimer*>("script") == nullptr) {
                QTimer* timer = new QTimer(m_Auth);
                timer->setObjectName("script");
                connect(timer, &QTimer::timeout, this, [this, script]() {
                    QFile file(script);
                    if (m_State == Authorizing && file.open(QIODevice::ReadOnly)) {
                        QStringList words = QString::fromUtf8(file.readAll()).simplified().split(' ');
                        file.close();
                        file.remove();
                        if (words.size() == 2) {
                            qInfo() << "QuickConnect: scripted" << words[0];
                            submitAuth(words[0], words[1]);
                        }
                    }
                });
                timer->start(300);
            }
        }
    });
    connect(m_Auth, &AuthClient::wrong, this, [this](QString kind) {
        if (m_State == Authorizing) {
            m_AuthError = kind == "password" ? tr("Wrong password.") : tr("Wrong code.");
            emit stateChanged();
        }
    });
    connect(m_Auth, &AuthClient::granted, this, [this](bool needsPairing) {
        if ((m_State == Connecting || m_State == Authorizing) && m_Computer && !needsPairing) {
            // The engine there knows us and has just been told to let us in
            dropAuth();
            {
                QWriteLocker lock(&m_Computer->lock);
                m_Computer->pairState = NvComputer::PS_PAIRED;
            }
            beginLaunch();
        }
        else if ((m_State == Connecting || m_State == Authorizing) && m_Computer) {
            // The engine's own pairing still has to happen, but its number
            // goes to the host by itself
            m_SilentPairing = true;
            m_PendingPairComputer.reset();
            m_PendingPairPin.clear();
            if (!m_FirstGrant.isValid()) {
                m_FirstGrant.start();
            }
            m_HostVersion = m_Auth->hostVersion();
            startPairing();
            m_Auth->sendPin(m_Pin);
            // Nobody is looking at this pairing, so it must not hang forever
            m_PairingWatchdog.start(PAIRING_WATCHDOG_TIMEOUT);
        }
    });
    connect(m_Auth, &AuthClient::denied, this, [this](QString reason) {
        if (m_State != Connecting && m_State != Authorizing) {
            return;
        }
        QString text;
        if (reason == "declined") {
            text = tr("The connection was declined on the other computer.");
        }
        else if (reason == "muted") {
            text = tr("The request was declined on the other computer. It does not accept new requests from this address for now — try again later.");
        }
        else if (reason == "timeout") {
            text = tr("Nobody answered the request on the other computer.");
        }
        else if (reason == "busy") {
            text = tr("The other computer is answering other requests right now. Try again in a minute.");
        }
        else if (reason == "attempts" || reason == "locked") {
            text = tr("Too many wrong attempts. Try again later.");
        }
        else if (reason == "nomethod") {
            text = tr("The other computer wants a sign-in method of its own for this device, but it is not set up.");
        }
        else {
            text = tr("The connection to the other computer was lost.");
        }
        fail(text);
    });

    bool knowsHost;
    {
        QReadLocker lock(&m_Computer->lock);
        knowsHost = !m_Computer->serverCert.isNull();
    }
    m_Auth->start(address.address(), HostConfig::clipPortForHttpPort(address.port()),
                  IdentityManager::get()->getCertificate(), IdentityManager::get()->getPrivateKey(), knowsHost);
}

void QuickConnect::legacyPairing()
{
    // The host may remember this device from a pairing we have lost, or hold
    // a request of ours nobody answered. Either makes it refuse a new one, so
    // its BoxoLight is asked to forget both first.
    NvAddress address;
    {
        QReadLocker lock(&m_Computer->lock);
        address = m_Computer->activeAddress;
    }

    quint64 attempt = m_Attempt;
    QPointer<QuickConnect> self(this);
    ClipLink::forgetDevice(address.address(), HostConfig::clipPortForHttpPort(address.port()),
                           IdentityManager::get()->getCertificate(),
                           IdentityManager::get()->getPrivateKey(),
                           this, [self, attempt]() {
        if (self && self->m_Attempt == attempt && self->m_State == Connecting && self->m_Computer) {
            self->startPairing();
        }
    });
}

void QuickConnect::startPairing()
{
    m_Pin = m_Manager->generatePinString();
    m_PendingPairComputer = m_Computer;
    m_PendingPairPin = m_Pin;
    m_PairingTimer.start();
    setState(Pairing);
    m_Manager->pairHost(m_Computer, m_Pin);
}

void QuickConnect::onPairingCompleted(QSharedPointer<NvComputer> computer, QString error)
{
    bool rejectedImmediately = false;
    if (computer == m_PendingPairComputer) {
        rejectedImmediately = m_PairingTimer.elapsed() < 5000;
        m_PendingPairComputer.reset();
        m_PendingPairPin.clear();
    }

    if (m_State != Pairing || computer != m_Computer) {
        // This attempt was cancelled. If it went through anyway,
        // the next connection simply won't need a PIN.
        return;
    }

    m_PairingWatchdog.stop();
    m_Pin.clear();
    bool silent = m_SilentPairing;
    qint64 took = m_PairingTimer.elapsed();
    dropAuth();

    if (error.isEmpty()) {
        qInfo() << "QuickConnect: paired in" << took << "ms";
        m_PairDetail.clear();
    }
    else {
        qWarning().noquote() << "QuickConnect: the pairing" << (silent ? "(done by the host itself)" : "(with a code typed there)")
                             << "failed after" << took << "ms:" << error.section('\n', 0, 0);
        // For the journal: what the user is told does not say which way it failed
        m_PairDetail = error;
    }

    if (silent && !error.isEmpty()) {
        // That pairing has ended and the host forgets what is left of it
        // when it is asked again, so asking again is safe. One failure of
        // this kind is usually a hiccup of the network.
        if (!retryPairing()) {
            failSilentPairing();
        }
        return;
    }

    if (!error.isEmpty()) {
        if (rejectedImmediately) {
            // Sunshine answers like this while a request from an earlier attempt
            // (for example from before the app was closed) is still waiting for its PIN.
            error = tr("The other computer declined the connection request.") + "\n" +
                    tr("Perhaps Decline was pressed there — then requests from this address are not accepted for 10 minutes. "
                       "Otherwise just try again.");
        }
        fail(error);
        return;
    }

    beginLaunch();
}

// Back to the start with the host: a new question, a new number. False if it
// has been tried enough, or the host would ask its user once more by now.
bool QuickConnect::retryPairing()
{
    if (m_PairRetries >= MAX_PAIRING_RETRIES || !m_Computer || !m_FirstGrant.isValid() ||
            m_FirstGrant.elapsed() >= PAIRING_RETRY_WINDOW) {
        return false;
    }

    m_PairRetries++;
    qInfo() << "QuickConnect: asking the host again, retry" << m_PairRetries << "of" << MAX_PAIRING_RETRIES
            << "-" << m_FirstGrant.elapsed() << "ms since it let us in";

    m_PendingPairComputer.reset();
    m_PendingPairPin.clear();
    m_Pin.clear();
    // Connecting, with nobody seeking: the host is found already. A moment
    // for it to tidy up, then beginPairing() (see the constructor).
    setState(Connecting);
    m_RetryTimer.start(PAIRING_RETRY_DELAY);
    return true;
}

void QuickConnect::failSilentPairing()
{
    fail(tr("The other computer allowed the connection, but it could not be opened. Try again."));
}

void QuickConnect::onPairingWatchdog()
{
    if (m_State != Pairing || !m_SilentPairing) {
        return;
    }

    qWarning() << "QuickConnect: the pairing has given no result in" << m_PairingTimer.elapsed()
               << "ms - host version" << m_HostVersion;
    m_PairDetail = tr("The pairing gave no result in %1 seconds.").arg(PAIRING_WATCHDOG_TIMEOUT / 1000);

    // That pairing cannot be stopped. Whatever it ends with, nobody waits
    // for it any more.
    m_PendingPairComputer.reset();
    m_PendingPairPin.clear();
    m_Pin.clear();

    // A host before version 3 may still hold the request that got stuck, and
    // would give it the number of a new one. Only newer hosts are asked again.
    bool hostCopes = m_HostVersion >= 3;
    dropAuth();
    if (!hostCopes || !retryPairing()) {
        failSilentPairing();
    }
}

void QuickConnect::beginLaunch()
{
    setState(Starting);

    if (!BoxoShell::sessionMode()) {
        // The main window only gets the host ready (finds it, pairs with it).
        // The desktop opens in a window - a process - of its own, which must
        // find the pairing saved.
        QString address = m_Address;
        m_Computer.reset();
        m_Manager->flushHosts();

        if (!m_DetachedId.isEmpty() && m_DetachedAddress.compare(address, Qt::CaseInsensitive) == 0 &&
                m_DetachedSeen.isValid() && m_DetachedSeen.elapsed() < HANDOVER_SILENCE_TIMEOUT) {
            // The window of an earlier attempt is still opening this very
            // desktop. Two of them would fight over the host, so that one is
            // waited for again.
            m_HandoverId = m_DetachedId;
            m_HandoverCommitted = m_DetachedCommitted;
            m_HandoverSeen = m_DetachedSeen;
            m_DetachedId.clear();
            qInfo() << "QuickConnect: session" << m_HandoverId << "is still opening" << address << "- waiting for it again";
            m_HandedOver = true;
            m_Unwatched = true;
            m_Timeout.start(HANDOVER_SILENCE_TIMEOUT);
            // Whether Cancel can stop that window (see cancellable)
            emit stateChanged();
            return;
        }

        if (!BoxoShell::startSession(address)) {
            fail(tr("Could not open the connection window."));
            return;
        }

        // Until that window tells how it went (sessionNotice)
        m_HandoverId = BoxoShell::startedSessionId();
        m_HandoverCommitted = false;
        m_HandoverSeen.start();
        m_HandedOver = true;
        m_Unwatched = true;
        qInfo() << "QuickConnect: handed over to session" << (m_HandoverId.isEmpty() ? QString("(without notices)") : m_HandoverId)
                << "after" << m_ConnectTimer.elapsed() << "ms";
        m_Timeout.start(m_HandoverId.isEmpty() ? HANDOVER_TIMEOUT : HANDOVER_START_TIMEOUT);
        // Whether Cancel can stop that window (see cancellable)
        emit stateChanged();
        return;
    }

    if (!tryLaunch()) {
        // The app list is fetched by the polling thread once we are paired
        m_Manager->startPolling();
        m_PollingStarted = true;
        m_Timeout.start(APP_SEEK_TIMEOUT);
    }
}

void QuickConnect::onComputerUpdated(QSharedPointer<NvComputer> computer)
{
    if (m_State == Starting && !m_HandedOver && computer == m_Computer) {
        tryLaunch();
    }
}

bool QuickConnect::tryLaunch()
{
    NvApp app;
    bool isResume = false;

    {
        QReadLocker lock(&m_Computer->lock);

        if (m_Computer->pairState != NvComputer::PS_PAIRED || m_Computer->appList.isEmpty()) {
            return false;
        }

        if (m_Computer->currentGameId != 0) {
            // Something is already running on the host, so pick it up
            // where it was left instead of asking questions.
            for (const NvApp& candidate : std::as_const(m_Computer->appList)) {
                if (candidate.id == m_Computer->currentGameId) {
                    app = candidate;
                    isResume = true;
                    break;
                }
            }

            if (!isResume) {
                return false;
            }
        }
        else {
            // Prefer the plain desktop
            for (const NvApp& candidate : std::as_const(m_Computer->appList)) {
                QString name = candidate.name.toLower();
                if (name == "desktop" || name == "рабочий стол") {
                    app = candidate;
                    break;
                }
            }

            if (!app.isInitialized()) {
                for (const NvApp& candidate : std::as_const(m_Computer->appList)) {
                    if (candidate.name.contains("desktop", Qt::CaseInsensitive)) {
                        app = candidate;
                        break;
                    }
                }
            }

            if (!app.isInitialized()) {
                app = m_Computer->appList.first();
            }
        }
    }

    if (BoxoShell::sessionMode()) {
        // From here on this window cannot be stopped, and the main window
        // has to know that. It may answer that Cancel has been pressed there.
        BoxoShell::notifyMain("launching");
        if (BoxoShell::stopAsked()) {
            qInfo() << "QuickConnect: the connection was cancelled in the main window";
            cancel();
            return true;
        }
    }

    m_Timeout.stop();
    stopAppPolling();

    QSharedPointer<NvComputer> computer = m_Computer;
    m_Computer.reset();
    rememberHost(m_Address, m_HostName);
    setState(Idle);

    Session* session = new Session(computer, app, StreamingPreferences::get());

    // The journal: it counts as a connection once the picture has come.
    // No receiver object: these run wherever the session says so, the window
    // may be on its way out by then.
    QJsonObject entry;
    entry["name"] = m_HostName.isEmpty() ? m_Address : m_HostName;
    entry["address"] = m_Address;
    entry["result"] = "failed";
    QString journalId = HostJournal::add(HostJournal::outgoingPath(), entry);
    connect(session, &Session::connectionStarted, [journalId]() {
        HostJournal::update(HostJournal::outgoingPath(), journalId, [](QJsonObject& entry) {
            entry["result"] = "session";
            entry["start"] = (double)QDateTime::currentMSecsSinceEpoch();
        });
    });
    connect(session, &Session::displayLaunchError, [journalId](QString text) {
        HostJournal::update(HostJournal::outgoingPath(), journalId, [text](QJsonObject& entry) {
            entry["text"] = text.section('\n', 0, 0);
        });
    });
    connect(session, &Session::sessionFinished, [journalId](int) {
        HostJournal::update(HostJournal::outgoingPath(), journalId, [](QJsonObject& entry) {
            if (entry["result"].toString() == "session" && !entry.contains("end")) {
                entry["end"] = (double)QDateTime::currentMSecsSinceEpoch();
            }
        });
    });

    emit sessionCreated(app.name, session, isResume);
    return true;
}

void QuickConnect::onTimeout()
{
    if (m_State == Connecting) {
        // The seeker already stopped polling when it timed out
        stopSeeking();
        m_ErrorText = tr("Computer %1 does not answer.").arg(m_Address) + "\n" +
                      tr("Check the address and make sure that This computer is turned on in BoxoLight on the other computer.");
        setState(Failed);
    }
    else if (m_State == Starting && m_HandedOver && m_HandoverId.isEmpty()) {
        // That window cannot reach us. By now it has the picture, or has
        // come out with what it has to say.
        endHandover();
    }
    else if (m_State == Starting && m_HandedOver) {
        // Not a sign of life from that window: it has crashed or hangs. It
        // is remembered, should it turn out to be alive after all.
        qWarning() << "QuickConnect: session" << m_HandoverId << "has been silent for" << m_HandoverSeen.elapsed() << "ms";
        detachHandover();
        fail(tr("The connection window stopped responding. Try again."));
        m_HandoverLost = true;
    }
    else if (m_State == Starting) {
        fail(tr("Could not get the list of applications from %1.").arg(m_HostName));
    }
}
