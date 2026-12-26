#include "hostmanager.h"
#include "hostconfig.h"

#include <QClipboard>
#include <QDesktopServices>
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
        setState(Failed, "Не удалось запустить фоновый процесс BoxoLight.");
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
        entry["kind"] = local.vpn ? "VPN" : (local.wireless ? "Wi-Fi" : "Локальная сеть");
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

    bool listening = HostConfig::sunshineListening();
    bool starting = m_StartRequested.isValid() && m_StartRequested.elapsed() < 25000;

    if (!listening) {
        m_External = false;
        if (m_AgentRunning && agent["mode"].toString() == "none") {
            setState(NotInstalled);
        }
        else if (m_AgentRunning && !agentError.isEmpty()) {
            setState(Failed, "Служба трансляции не запускается. Подробности — в файле sunshine.log в папке " +
                     HostConfig::hostDir());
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
                                 QString() : "Логин или пароль не подошли.");
                }
                else {
                    setState(Failed, "Служба трансляции не приняла пароль BoxoLight. Выключите и включите переключатель.");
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
        emit pinResult(ok, ok ? "Устройство подключено." :
                                "PIN не подошёл. Проверьте код на экране подключающегося и попробуйте ещё раз.");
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
