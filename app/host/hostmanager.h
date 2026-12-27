#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

class QNetworkReply;

// BoxoLight: what the "This computer" page shows and does. Talks to the
// background agent and to the web API of Sunshine on this machine.
class HostManager : public QObject
{
    Q_OBJECT

public:
    enum State {
        NotInstalled,   // no Sunshine on this computer
        Stopped,        // not accepting connections
        Starting,
        Running,        // accepting connections
        NeedLogin,      // Sunshine runs on its own and we don't know its password
        Failed,
    };
    Q_ENUM(State)

    explicit HostManager(QObject* parent = nullptr);

    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(bool external READ external NOTIFY changed)
    Q_PROPERTY(bool agentRunning READ agentRunning NOTIFY changed)
    Q_PROPERTY(bool clipboardActive READ clipboardActive NOTIFY changed)
    Q_PROPERTY(bool legacyPin READ legacyPin NOTIFY changed)
    Q_PROPERTY(bool canInstallSunshine READ canInstallSunshine CONSTANT)
    Q_PROPERTY(QString errorText READ errorText NOTIFY changed)
    Q_PROPERTY(QString hostName READ hostName CONSTANT)
    Q_PROPERTY(QVariantList addresses READ addresses NOTIFY addressesChanged)
    Q_PROPERTY(QVariantList pendingPairings READ pendingPairings NOTIFY pendingChanged)
    Q_PROPERTY(QVariantList clients READ clients NOTIFY clientsChanged)
    Q_PROPERTY(bool autostart READ autostart WRITE setAutostart NOTIFY changed)
    // --- Security ---
    // Somebody is connected right now: {name, user, address, trusted, since}
    Q_PROPERTY(QVariantMap session READ session NOTIFY securityChanged)
    Q_PROPERTY(bool sessionActive READ sessionActive NOTIFY securityChanged)
    // While somebody is connected nothing here can be changed: the mouse may be theirs
    Q_PROPERTY(bool securityLocked READ sessionActive NOTIFY securityChanged)
    Q_PROPERTY(bool hasPassword READ hasPassword NOTIFY securityChanged)
    Q_PROPERTY(bool hasTotp READ hasTotp NOTIFY securityChanged)
    // The privacy mode: whether this computer can do it, and whether the
    // one who is connected may turn it on
    Q_PROPERTY(bool privacySupported READ privacySupported CONSTANT)
    Q_PROPERTY(bool privacyAllowed READ privacyAllowed NOTIFY securityChanged)
    // {fingerprint, name, user, address, seen, trusted, policy, hasPassword, hasTotp}
    Q_PROPERTY(QVariantList trustedDevices READ trustedDevices NOTIFY securityChanged)
    Q_PROPERTY(QVariantList recentDevices READ recentDevices NOTIFY securityChanged)
    // The page is on screen: refresh often
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)

    State state() const { return m_State; }
    bool external() const { return m_External; }
    bool agentRunning() const { return m_AgentRunning; }
    bool clipboardActive() const { return m_ClipboardActive; }
    bool legacyPin() const { return m_LegacyPin; }
    bool canInstallSunshine() const;
    QString errorText() const { return m_ErrorText; }
    QString hostName() const;
    QVariantList addresses() const { return m_Addresses; }
    QVariantList pendingPairings() const { return m_Pending; }
    QVariantList clients() const { return m_Clients; }
    bool autostart() const;
    void setAutostart(bool enabled);
    bool active() const { return m_Active; }
    void setActive(bool active);

    Q_INVOKABLE void start();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void submitPin(QString pairingId, QString pin, QString name);
    Q_INVOKABLE void rejectPairing(QString pairingId, QString muteAddress = QString());
    Q_INVOKABLE void unpair(QString uuid);
    Q_INVOKABLE void renameClient(QString uuid, QString name);
    Q_INVOKABLE void setLogin(QString user, QString password);
    Q_INVOKABLE void installSunshine();
    Q_INVOKABLE void openWebUi();
    Q_INVOKABLE void copyText(QString text);

    QVariantMap session() const { return m_Session; }
    bool sessionActive() const { return !m_Session.isEmpty(); }
    bool hasPassword() const { return m_HasPassword; }
    bool hasTotp() const { return m_HasTotp; }
    bool privacySupported() const;
    bool privacyAllowed() const { return m_PrivacyAllowed; }
    Q_INVOKABLE bool setPrivacyAllowed(bool allowed);
    QVariantList trustedDevices() const { return m_Trusted; }
    QVariantList recentDevices() const { return m_Recent; }

    // An empty fingerprint means "for everybody"
    Q_INVOKABLE bool setPassword(QString fingerprint, QString password);
    Q_INVOKABLE bool clearPassword(QString fingerprint);
    // A new secret for the authenticator app: {secret, uri}. Nothing is kept
    // until confirmTotp() gets a code made from it.
    Q_INVOKABLE QVariantMap newTotp(QString fingerprint);
    Q_INVOKABLE bool confirmTotp(QString fingerprint, QString secret, QString code);
    Q_INVOKABLE bool clearTotp(QString fingerprint);
    Q_INVOKABLE bool setTrusted(QString fingerprint, bool trusted);
    Q_INVOKABLE bool setPolicy(QString fingerprint, QString policy);
    Q_INVOKABLE bool forgetDevice(QString fingerprint);
    // Ends the session of whoever is connected
    Q_INVOKABLE void disconnectSession();

    // The journal of connections: to this computer (incoming) or from it
    Q_INVOKABLE QVariantList journal(bool incoming);
    Q_INVOKABLE void clearJournal(bool incoming);

signals:
    void changed();
    void addressesChanged();
    void pendingChanged();
    void clientsChanged();
    void activeChanged();
    void pinResult(bool ok, QString message);
    void securityChanged();

private:
    QNetworkReply* api(const QByteArray& verb, const QString& path, const QJsonObject& body = QJsonObject());
    void setState(State state, const QString& error = QString());
    void requestLists();
    void readSecurity(const QJsonObject& agent);
    bool changeSecurity(const QString& fingerprint, const std::function<void(QJsonObject&)>& change);

    State m_State = Stopped;
    bool m_External = false;
    bool m_AgentRunning = false;
    bool m_ClipboardActive = false;
    bool m_LegacyPin = false;
    bool m_Active = false;
    QString m_ErrorText;
    QVariantList m_Addresses;
    QVariantList m_Pending;
    QVariantList m_Clients;
    QVariantMap m_Session;
    bool m_HasPassword = false;
    bool m_PrivacyAllowed = false;
    bool m_HasTotp = false;
    QVariantList m_Trusted;
    QVariantList m_Recent;
    QTimer m_Timer;
    enum { IDLE_INTERVAL = 4000, MUTE_SECONDS = 600 };

    QElapsedTimer m_StartRequested;
    QElapsedTimer m_StopRequested;
    int m_AgentMisses = 0;
    QNetworkAccessManager m_Nam;
    QPointer<QNetworkReply> m_ClientsReply;
    QPointer<QNetworkReply> m_PendingReply;
};
