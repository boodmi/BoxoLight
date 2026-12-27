#include "hostmanager.h"
#include "hostjournal.h"
#include "curtain.h"
#include "backend/boxolang.h"
#include "hostconfig.h"
#include "hostsecurity.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QLocale>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QProcess>
#include <QSettings>
#include <QSysInfo>
#include <QUrl>

#define SER_EXTUSER "hostextuser"
#define SER_EXTPASS "hostextpass"

#define SUNSHINE_DOWNLOAD_URL "https://github.com/LizardByte/Sunshine/releases/latest"

HostManager::HostManager(QObject* parent)
    : QObject(parent)
{
    connect(&m_Timer, &QTimer::timeout, this, &HostManager::refresh);
    m_Timer.start(IDLE_INTERVAL);

    // Don't slow the start of the UI down
    QTimer::singleShot(300, this, &HostManager::refresh);
}

QString HostManager::hostName() const
{
    return QSysInfo::machineHostName();
}

bool HostManager::canInstallSunshine() const
{
    return !HostConfig::bundledSunshinePackage().isEmpty();
}

bool HostManager::autostart() const
{
    return HostConfig::autostartEnabled();
}

void HostManager::setAutostart(bool enabled)
{
    if (enabled != HostConfig::autostartEnabled()) {
        HostConfig::setAutostartEnabled(enabled);
        emit changed();
    }
}

void HostManager::setActive(bool active)
{
    if (m_Active != active) {
        m_Active = active;
        m_Timer.start(active ? 1500 : IDLE_INTERVAL);
        emit activeChanged();
        if (active) {
            refresh();
        }
    }
}

void HostManager::setState(State state, const QString& error)
{
    bool notify = m_State != state || m_ErrorText != error;
    m_State = state;
    m_ErrorText = error;
    if (state != Running) {
        if (!m_Pending.isEmpty()) {
            m_Pending.clear();
            emit pendingChanged();
        }
        if (!m_Clients.isEmpty()) {
            m_Clients.clear();
            emit clientsChanged();
        }
    }
    if (notify) {
        emit changed();
    }
}

void HostManager::start()
{
    m_StopRequested.invalidate();
    if (!HostConfig::startAgent()) {
        setState(Failed, Tr("Could not start the background process of BoxoLight."));
        return;
    }
    m_StartRequested.start();
    setState(Starting);
    QTimer::singleShot(700, this, &HostManager::refresh);
}

void HostManager::stop()
{
    HostConfig::agentCommand("quit", 1000);
    m_StartRequested.invalidate();
    // The service needs a few seconds to go away; it is not somebody else's meanwhile
    m_StopRequested.start();
    setState(Stopped);
    QTimer::singleShot(600, this, &HostManager::refresh);
    QTimer::singleShot(3000, this, &HostManager::refresh);
    QTimer::singleShot(8500, this, &HostManager::refresh);
}

void HostManager::refresh()
{
    QVariantList addresses;
    const auto localAddresses = HostConfig::localAddresses();
    for (const HostConfig::LocalAddress& local : localAddresses) {
        QVariantMap entry;
        entry["address"] = local.address;
        entry["kind"] = local.vpn ? "VPN" : (local.wireless ? "Wi-Fi" : Tr("Local network"));
        addresses.append(entry);
    }
    if (addresses != m_Addresses) {
        m_Addresses = addresses;
        emit addressesChanged();
    }

    QJsonObject agent = QJsonDocument::fromJson(HostConfig::agentCommand("status", 250)).object();
    if (m_AgentRunning != !agent.isEmpty() || m_ClipboardActive != agent["clipboard"].toBool()) {
        m_AgentRunning = !agent.isEmpty();
        m_ClipboardActive = agent["clipboard"].toBool();
        emit changed();
    }
    QString agentError = agent["error"].toString();
    readSecurity(agent);

    bool listening = HostConfig::sunshineListening();
    bool starting = m_StartRequested.isValid() && m_StartRequested.elapsed() < 25000;

    if (!listening) {
        m_External = false;
        if (m_AgentRunning && agent["mode"].toString() == "none") {
            setState(NotInstalled);
        }
        else if (m_AgentRunning && !agentError.isEmpty()) {
            setState(Failed, Tr("The streaming service does not start. The details are in the file sunshine.log in the folder %1").arg(HostConfig::hostDir()));
        }
        else if (m_AgentRunning || starting) {
            setState(Starting);
        }
        else if (HostConfig::findSunshine().isEmpty()) {
            setState(NotInstalled);
        }
        else {
            setState(Stopped);
        }
        return;
    }

    if (m_StopRequested.isValid() && m_StopRequested.elapsed() < 8000 && !m_AgentRunning) {
        // Switched off a moment ago and still closing
        setState(Stopped);
        return;
    }

    // An agent that is busy (or closing) doesn't answer for a moment. That
    // alone doesn't make the Sunshine here somebody else's.
    if (m_AgentRunning) {
        m_AgentMisses = 0;
    }
    else if (!m_External && ++m_AgentMisses < 3) {
        return;
    }

    // Sunshine answers. It's ours if our agent started it.
    bool external = !(m_AgentRunning && agent["mode"].toString() == "managed");
    if (external != m_External) {
        m_External = external;
        emit changed();
    }
    m_StartRequested.invalidate();

    if (m_External && QSettings().value(SER_EXTUSER).toString().isEmpty()) {
        setState(NeedLogin);
        return;
    }

    requestLists();
}

QNetworkReply* HostManager::api(const QByteArray& verb, const QString& path, const QJsonObject& body)
{
    QString user, password;
    if (m_External) {
        QSettings settings;
        user = settings.value(SER_EXTUSER).toString();
        password = settings.value(SER_EXTPASS).toString();
    }
    else {
        QJsonObject credentials = HostConfig::managedCredentials();
        user = credentials["user"].toString();
        password = credentials["pass"].toString();
    }

    QNetworkRequest request(QUrl(QString("https://127.0.0.1:%1%2").arg(HostConfig::webPort()).arg(path)));
    request.setRawHeader("Authorization", "Basic " + (user + ":" + password).toUtf8().toBase64());
    request.setTransferTimeout(5000);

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

static int httpStatus(QNetworkReply* reply)
{
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

void HostManager::requestLists()
{
    if (m_ClientsReply.isNull()) {
        QNetworkReply* reply = m_ClientsReply = api("GET", "/api/clients/list");
        connect(reply, &QNetworkReply::finished, this, [this, reply]() {
            int status = httpStatus(reply);
            if (status == 401) {
                if (m_External) {
                    setState(NeedLogin, QSettings().value(SER_EXTUSER).toString().isEmpty() ?
                                 QString() : Tr("The login or the password is wrong."));
                }
                else {
                    setState(Failed, Tr("The streaming service did not accept the password of BoxoLight. Turn the switch off and on again."));
                }
                return;
            }
            if (status != 200) {
                if (m_State != Running && !(m_StopRequested.isValid() && m_StopRequested.elapsed() < 10000)) {
                    // The web server comes up a little later than the rest
                    setState(Starting);
                }
                return;
            }

            QVariantList clients;
            const QJsonArray array = QJsonDocument::fromJson(reply->readAll()).object()["named_certs"].toArray();
            for (const QJsonValue& value : array) {
                QVariantMap client;
                client["name"] = value["name"].toString();
                client["uuid"] = value["uuid"].toString();
                // Our own name for the device, if the user gave it one
                QString alias = QSettings().value("hostclientnames/" + value["uuid"].toString()).toString();
                client["title"] = alias.isEmpty() ? value["name"].toString() : alias;
                clients.append(client);
            }

            if (clients != m_Clients) {
                m_Clients = clients;
                emit clientsChanged();
            }
            bool wasRunning = m_State == Running;
            setState(Running);
            if (!wasRunning) {
                // Whoever is waiting for an answer should be shown right away
                QTimer::singleShot(0, this, &HostManager::requestLists);
            }
        });
    }

    if (m_PendingReply.isNull() && !m_LegacyPin) {
        QNetworkReply* reply = m_PendingReply = api("GET", "/api/pin");
        connect(reply, &QNetworkReply::finished, this, [this, reply]() {
            int status = httpStatus(reply);
            if (status == 404 || status == 405) {
                // An older Sunshine: it can't tell who is waiting,
                // it only takes a PIN.
                m_LegacyPin = true;
                emit changed();
                return;
            }
            if (status != 200) {
                return;
            }

            QVariantList pending;
            const QJsonArray array = QJsonDocument::fromJson(reply->readAll()).object()["pairings"].toArray();
            for (const QJsonValue& value : array) {
                QVariantMap pairing;
                pairing["id"] = value["id"].toString();
                pairing["name"] = value["name"].toString();
                pairing["address"] = HostConfig::plainAddress(value["address"].toString());
                if (!m_External && HostConfig::addressMuted(value["address"].toString())) {
                    // The agent is about to turn it away
                    continue;
                }
                pending.append(pairing);
            }

            if (pending != m_Pending && m_State == Running) {
                m_Pending = pending;
                emit pendingChanged();
            }
        });
    }
}

void HostManager::submitPin(QString pairingId, QString pin, QString name)
{
    name = name.trimmed();
    if (name.isEmpty()) {
        name = "BoxoLight";
    }

    QJsonObject body;
    body["pin"] = pin.trimmed();
    body["name"] = name;
    if (!pairingId.isEmpty()) {
        body["pairing_id"] = pairingId;
    }

    QNetworkReply* reply = api("POST", "/api/pin", body);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        bool ok = httpStatus(reply) == 200 &&
                QJsonDocument::fromJson(reply->readAll()).object()["status"].toBool();
        emit pinResult(ok, ok ? Tr("The device is connected.") :
                                Tr("Wrong PIN. Check the code on the screen of the connecting device and try again."));
        refresh();
    });
}

void HostManager::rejectPairing(QString pairingId, QString muteAddress)
{
    if (!muteAddress.isEmpty()) {
        // Whoever keeps asking from there won't be shown for a while
        HostConfig::muteAddress(muteAddress, MUTE_SECONDS);
    }

    QJsonObject body;
    body["pairing_id"] = pairingId;
    QNetworkReply* reply = api("DELETE", "/api/pin", body);
    connect(reply, &QNetworkReply::finished, this, &HostManager::refresh);
}

void HostManager::unpair(QString uuid)
{
    QJsonObject body;
    body["uuid"] = uuid;
    QNetworkReply* reply = api("POST", "/api/clients/unpair", body);
    connect(reply, &QNetworkReply::finished, this, &HostManager::refresh);
}

void HostManager::setLogin(QString user, QString password)
{
    QSettings settings;
    settings.setValue(SER_EXTUSER, user.trimmed());
    settings.setValue(SER_EXTPASS, password);
    m_LegacyPin = false;
    refresh();
}

void HostManager::renameClient(QString uuid, QString name)
{
    if (uuid.isEmpty()) {
        return;
    }

    QSettings settings;
    name = name.trimmed();
    if (name.isEmpty()) {
        settings.remove("hostclientnames/" + uuid);
    }
    else {
        settings.setValue("hostclientnames/" + uuid, name);
    }
    refresh();
}

void HostManager::installSunshine()
{
    QString package = HostConfig::bundledSunshinePackage();
    if (!package.isEmpty() &&
            QProcess::startDetached("pkexec", QStringList() << "apt-get" << "install" << "-y" << package)) {
        return;
    }
    QDesktopServices::openUrl(QUrl(SUNSHINE_DOWNLOAD_URL));
}

void HostManager::openWebUi()
{
    QUrl url(QString("https://localhost:%1").arg(HostConfig::webPort()));
    if (!m_External) {
        // Nobody knows the password we made up for it, so we sign in ourselves
        QJsonObject credentials = HostConfig::managedCredentials();
        url.setUserName(credentials["user"].toString());
        url.setPassword(credentials["pass"].toString());
    }
    QDesktopServices::openUrl(url);
}

void HostManager::copyText(QString text)
{
    QGuiApplication::clipboard()->setText(text);
}

// --- Security ---

static QString seenText(qint64 when)
{
    if (when <= 0) {
        return QString();
    }
    QDateTime time = QDateTime::fromMSecsSinceEpoch(when);
    qint64 days = time.date().daysTo(QDate::currentDate());
    if (days <= 0) {
        return Tr("today at %1").arg(time.toString("HH:mm"));
    }
    if (days == 1) {
        return Tr("yesterday at %1").arg(time.toString("HH:mm"));
    }
    return QLocale(BoxoLang::current()).toString(time.date(), "d MMMM yyyy");
}

void HostManager::readSecurity(const QJsonObject& agent)
{
    QVariantMap session;
    QJsonObject current = agent["session"].toObject();
    if (!current.isEmpty()) {
        session["fingerprint"] = current["fingerprint"].toString();
        session["name"] = current["name"].toString();
        session["user"] = current["user"].toString();
        session["address"] = current["address"].toString();
        session["trusted"] = current["trusted"].toBool();
        qint64 since = (qint64)current["since"].toDouble();
        session["since"] = since > 0 ? QDateTime::fromMSecsSinceEpoch(since).toString("HH:mm") : QString();
    }

    QJsonObject store = HostSecurity::load();
    QJsonObject general = store["general"].toObject();
    bool hasPassword = !general["password"].toObject().isEmpty();
    bool hasTotp = !general["totp"].toString().isEmpty();

    struct Entry { qint64 seen; QVariantMap map; };
    QList<Entry> trusted, recent;
    QJsonObject devices = store["devices"].toObject();
    for (auto it = devices.begin(); it != devices.end(); ++it) {
        QJsonObject device = it.value().toObject();
        qint64 seen = (qint64)device["lastSeen"].toDouble();
        QVariantMap map;
        map["fingerprint"] = it.key();
        map["name"] = device["name"].toString(Tr("Device"));
        map["user"] = device["user"].toString();
        map["address"] = device["address"].toString();
        map["seen"] = seenText(seen);
        map["trusted"] = device["trusted"].toBool();
        map["policy"] = device["policy"].toString("general");
        map["hasPassword"] = !device["password"].toObject().isEmpty();
        map["hasTotp"] = !device["totp"].toString().isEmpty();
        (device["trusted"].toBool() ? trusted : recent).append({ seen, map });
    }

    auto sorted = [](QList<Entry>& list, int limit) {
        std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.seen > b.seen; });
        QVariantList out;
        for (const Entry& entry : list) {
            if (out.size() >= limit) {
                break;
            }
            out.append(entry.map);
        }
        return out;
    };
    QVariantList trustedList = sorted(trusted, 200);
    QVariantList recentList = sorted(recent, 12);

    bool privacyAllowed = store["general"].toObject()["privacy"].toBool();

    if (session != m_Session || hasPassword != m_HasPassword || hasTotp != m_HasTotp ||
            privacyAllowed != m_PrivacyAllowed || trustedList != m_Trusted || recentList != m_Recent) {
        m_PrivacyAllowed = privacyAllowed;
        m_Session = session;
        m_HasPassword = hasPassword;
        m_HasTotp = hasTotp;
        m_Trusted = trustedList;
        m_Recent = recentList;
        emit securityChanged();
    }
}

bool HostManager::changeSecurity(const QString& fingerprint, const std::function<void(QJsonObject&)>& change)
{
    // Asked again right here: the page may be a moment behind
    QJsonObject agent = QJsonDocument::fromJson(HostConfig::agentCommand("status", 250)).object();
    if (!agent["session"].toObject().isEmpty()) {
        readSecurity(agent);
        return false;
    }

    bool found = true;
    bool ok = HostSecurity::modify([&](QJsonObject& store) {
        if (fingerprint.isEmpty()) {
            QJsonObject general = store["general"].toObject();
            change(general);
            store["general"] = general;
            return;
        }
        QJsonObject devices = store["devices"].toObject();
        if (!devices.contains(fingerprint)) {
            found = false;
            return;
        }
        QJsonObject device = devices[fingerprint].toObject();
        change(device);
        if (device.isEmpty()) {
            devices.remove(fingerprint);
        }
        else {
            devices[fingerprint] = device;
        }
        store["devices"] = devices;
    });

    // Access that was given under the old settings doesn't outlive them
    HostConfig::agentCommand("revoke", 1000);
    readSecurity(agent);
    return ok && found;
}

bool HostManager::setPassword(QString fingerprint, QString password)
{
    if (password.length() < 6) {
        return false;
    }
    return changeSecurity(fingerprint, [&](QJsonObject& entry) {
        entry["password"] = HostSecurity::makePassword(password);
    });
}

bool HostManager::privacySupported() const
{
    return Curtain::supported() || !qEnvironmentVariableIsEmpty("BOXOLIGHT_PRIVACY_TEST");
}

bool HostManager::setPrivacyAllowed(bool allowed)
{
    return changeSecurity(QString(), [allowed](QJsonObject& entry) {
        entry["privacy"] = allowed;
    });
}

bool HostManager::clearPassword(QString fingerprint)
{
    return changeSecurity(fingerprint, [](QJsonObject& entry) {
        entry.remove("password");
    });
}

QVariantMap HostManager::newTotp(QString fingerprint)
{
    QString secret = HostSecurity::newTotpSecret();
    QString account = hostName();
    if (!fingerprint.isEmpty()) {
        QJsonObject device = HostSecurity::load()["devices"].toObject()[fingerprint].toObject();
        account += " (" + device["name"].toString(Tr("device")) + ")";
    }

    QString grouped;
    for (int i = 0; i < secret.length(); i += 4) {
        grouped += (i > 0 ? " " : "") + secret.mid(i, 4);
    }

    QVariantMap result;
    result["secret"] = secret;
    result["grouped"] = grouped;
    result["uri"] = HostSecurity::totpUri(secret, account);
    return result;
}

bool HostManager::confirmTotp(QString fingerprint, QString secret, QString code)
{
    code.remove(' ');
    qint64 step = HostSecurity::totpStep();
    bool match = false;
    for (qint64 offset = -1; offset <= 1 && !secret.isEmpty(); offset++) {
        match = match || HostSecurity::totpCode(secret, step + offset) == code;
    }
    if (!match) {
        return false;
    }
    return changeSecurity(fingerprint, [&](QJsonObject& entry) {
        entry["totp"] = secret;
    });
}

bool HostManager::clearTotp(QString fingerprint)
{
    return changeSecurity(fingerprint, [](QJsonObject& entry) {
        entry.remove("totp");
    });
}

bool HostManager::setTrusted(QString fingerprint, bool trusted)
{
    if (fingerprint.isEmpty()) {
        return false;
    }
    return changeSecurity(fingerprint, [&](QJsonObject& entry) {
        entry["trusted"] = trusted;
        if (!trusted) {
            // What was set up for it goes with the trust
            entry.remove("policy");
            entry.remove("password");
            entry.remove("totp");
        }
    });
}

bool HostManager::setPolicy(QString fingerprint, QString policy)
{
    if (fingerprint.isEmpty() || (policy != "general" && policy != "own" && policy != "none")) {
        return false;
    }
    return changeSecurity(fingerprint, [&](QJsonObject& entry) {
        entry["policy"] = policy;
    });
}

bool HostManager::forgetDevice(QString fingerprint)
{
    if (fingerprint.isEmpty()) {
        return false;
    }
    return changeSecurity(fingerprint, [](QJsonObject& entry) {
        entry = QJsonObject();
    });
}

void HostManager::disconnectSession()
{
    HostConfig::agentCommand("kick", 1000);
    QTimer::singleShot(400, this, &HostManager::refresh);
}

// "5 min", "1 h 20 min"
static QString durationText(qint64 ms)
{
    qint64 seconds = qMax<qint64>(0, ms / 1000);
    if (seconds < 60) {
        return Tr("%1 s").arg(seconds);
    }
    qint64 minutes = seconds / 60;
    if (minutes < 60) {
        return Tr("%1 min").arg(minutes);
    }
    return Tr("%1 h %2 min").arg(minutes / 60).arg(minutes % 60);
}

static QString whenText(qint64 when)
{
    QDateTime time = QDateTime::fromMSecsSinceEpoch(when);
    qint64 days = time.date().daysTo(QDate::currentDate());
    if (days <= 1) {
        return seenText(when);
    }
    return QLocale(BoxoLang::current()).toString(time.date(), "d MMMM yyyy") + ", " + time.toString("HH:mm");
}

QVariantList HostManager::journal(bool incoming)
{
    QVariantList list;
    QString path = incoming ? HostJournal::incomingPath() : HostJournal::outgoingPath();
    const QJsonArray entries = HostJournal::load(path);
    for (const QJsonValue& value : entries) {
        QJsonObject entry = value.toObject();
        QVariantMap map;
        map["name"] = entry["name"].toString();
        map["user"] = entry["user"].toString();
        map["address"] = entry["address"].toString();
        map["trusted"] = entry["trusted"].toBool();
        map["result"] = entry["result"].toString();
        map["how"] = entry["how"].toString();
        map["ended"] = entry["ended"].toString();
        map["text"] = entry["text"].toString();
        map["when"] = whenText((qint64)entry["t"].toDouble());

        qint64 start = (qint64)entry["start"].toDouble();
        qint64 end = (qint64)entry["end"].toDouble();
        bool active = entry["result"].toString() == "session" && !entry.contains("end");
        if (active && incoming) {
            // Only the session that is on right now can be open
            active = sessionActive();
        }
        map["active"] = active;
        map["duration"] = start > 0 && end >= start + 1000 ? durationText(end - start) : QString();
        list.append(map);
    }
    return list;
}

void HostManager::clearJournal(bool incoming)
{
    HostJournal::clear(incoming ? HostJournal::incomingPath() : HostJournal::outgoingPath());
}
