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
#define HANDOVER_TIMEOUT 20000

QuickConnect::QuickConnect(QObject* parent)
    : QObject(parent),
      m_State(Idle),
      m_Seeker(nullptr),
      m_PollingStarted(false)
{
    m_Timeout.setSingleShot(true);
    connect(&m_Timeout, &QTimer::timeout, this, &QuickConnect::onTimeout);
    loadHosts();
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
    m_State = state;
    qInfo() << "QuickConnect:" << state << m_HostName << m_ErrorText << (state == Pairing ? m_Pin : QString()) << m_AuthKinds << m_AuthWait << m_AuthError << m_SilentPairing;
    emit stateChanged();
}

void QuickConnect::stopSeeking()
{
    if (m_Seeker != nullptr) {
        m_Seeker->disconnect(this);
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
    bool wasSeeking = m_State == Connecting;

    m_Timeout.stop();
    stopSeeking();
    stopAppPolling();

    if (wasSeeking && m_Manager) {
        // The seeker started polling and will not stop it on its own now
        m_Manager->stopPollingAsync();
    }

    if (!m_Address.isEmpty()) {
        QJsonObject entry;
        entry["name"] = m_HostName.isEmpty() ? m_Address : m_HostName;
        entry["address"] = m_Address;
        entry["result"] = "failed";
        entry["text"] = text.section('\n', 0, 0);
        HostJournal::add(HostJournal::outgoingPath(), entry);
    }

    m_Computer.reset();
    m_HandedOver = false;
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

    bool wasSeeking = m_State == Connecting;

    m_Timeout.stop();
    stopSeeking();
    stopAppPolling();

    if (wasSeeking && m_Manager) {
        m_Manager->stopPollingAsync();
    }

    m_Computer.reset();
    m_HandedOver = false;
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

void QuickConnect::sessionAppeared()
{
    if (m_HandedOver) {
        cancel();
    }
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

    m_Address = address;
    m_HostName = address;
    m_HostAddress = address;
    m_ErrorText.clear();
    m_Pin.clear();
    m_Computer.reset();
    m_HandedOver = false;
    m_Attempt++;
    dropAuth();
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

// An address we have connected to before may belong to a different host now:
// Sunshine was reinstalled there, or BoxoLight started its own Sunshine in
// place of the one that ran as a service. The host we remember never answers
// then, because whoever answers has another identity. Ask the address who it
// is, and if it's somebody new, forget the old host and start from scratch.
void QuickConnect::probeKnownHost()
{
    QUrl url = QUrl::fromUserInput("moonlight://" + m_Address);
    if (!url.isValid() || url.host().isEmpty()) {
        return;
    }
    NvAddress target(url.host(), url.port(DEFAULT_HTTP_PORT));

    QString knownUuid;
    const auto computers = m_Manager->getComputers();
    for (const QSharedPointer<NvComputer>& computer : computers) {
        const auto addresses = computer->uniqueAddresses();
        for (const NvAddress& known : addresses) {
            if (known.address().compare(target.address(), Qt::CaseInsensitive) == 0 &&
                    known.port() == target.port()) {
                QReadLocker lock(&computer->lock);
                knownUuid = computer->uuid;
            }
        }
    }
    if (knownUuid.isEmpty()) {
        return;
    }

    // Hosts are told apart by the key of their certificate now ("spki-...").
    // Whoever answers a plain question can't be compared with that, only
    // with the identifiers of old.
    bool comparable = !knownUuid.startsWith("spki-", Qt::CaseInsensitive);

    QPointer<QuickConnect> self(this);
    QString address = m_Address;
    quint64 attempt = m_Attempt;
    QThreadPool::globalInstance()->start([self, address, target, knownUuid, comparable, attempt]() {
        QString answeredUuid;
        try {
            NvHTTP http(target, 0, QSslCertificate(), false);
            answeredUuid = NvHTTP::getXmlString(http.getServerInfo(NvHTTP::NVLL_NONE), "uniqueid");
        } catch (...) {
            // Nobody there. The regular flow reports that.
        }

        QMetaObject::invokeMethod(qApp, [self, address, target, knownUuid, answeredUuid, comparable, attempt]() {
            if (self.isNull() || self->m_State != Connecting || self->m_Attempt != attempt ||
                    self->m_Manager.isNull() || answeredUuid.isEmpty()) {
                return;
            }

            auto startOver = [self, address, target, attempt]() {
                if (self.isNull() || self->m_State != Connecting || self->m_Attempt != attempt ||
                        self->m_Manager.isNull() || self->m_Seeker == nullptr) {
                    return;
                }

                qInfo() << "QuickConnect: another host answers at" << address << "- forgetting the old one";

                self->stopSeeking();
                // The seeker we have just dropped was polling
                self->m_Manager->stopPollingAsync();
                const auto computers = self->m_Manager->getComputers();
                for (const QSharedPointer<NvComputer>& computer : computers) {
                    const auto addresses = computer->uniqueAddresses();
                    for (const NvAddress& known : addresses) {
                        if (known.address().compare(target.address(), Qt::CaseInsensitive) == 0 &&
                                known.port() == target.port()) {
                            self->m_Manager->deleteHost(computer);
                            break;
                        }
                    }
                }
                self->startSeeking();
            };

            if (comparable) {
                if (answeredUuid.compare(knownUuid, Qt::CaseInsensitive) != 0) {
                    startOver();
                }
            }
            else {
                // Somebody answers at the address, so the host we remember
                // should show up in a moment. If it doesn't, it isn't it.
                QTimer::singleShot(7000, self.data(), startOver);
            }
        }, Qt::QueuedConnection);
    });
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
    if (m_State != Connecting) {
        return;
    }

    // The seeker has already stopped its polling
    stopSeeking();

    m_Computer = computer;

    NvComputer::PairState pairState;
    {
        QReadLocker lock(&computer->lock);
        m_HostName = computer->name;
        m_HostAddress = computer->activeAddress.address();
        pairState = computer->pairState;
    }

    if (pairState == NvComputer::PS_PAIRED) {
        beginLaunch();
    }
    else {
        beginPairing();
    }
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
            startPairing();
            m_Auth->sendPin(m_Pin);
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

    m_Pin.clear();
    bool silent = m_SilentPairing;
    dropAuth();
    if (silent && !error.isEmpty()) {
        fail(tr("The other computer allowed the connection, but it could not be opened. Try again."));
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
        if (!BoxoShell::startSession(address)) {
            fail(tr("Could not open the connection window."));
            return;
        }
        // Until that window tells it is there (sessionAppeared)
        m_HandedOver = true;
        m_Timeout.start(HANDOVER_TIMEOUT);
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
    else if (m_State == Starting && m_HandedOver) {
        cancel();
    }
    else if (m_State == Starting) {
        fail(tr("Could not get the list of applications from %1.").arg(m_HostName));
    }
}
