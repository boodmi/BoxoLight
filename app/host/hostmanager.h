#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
#include <QVariantList>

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

signals:
    void changed();
    void addressesChanged();
    void pendingChanged();
    void clientsChanged();
    void activeChanged();
    void pinResult(bool ok, QString message);

private:
    QNetworkReply* api(const QByteArray& verb, const QString& path, const QJsonObject& body = QJsonObject());
    void setState(State state, const QString& error = QString());
    void requestLists();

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
    QTimer m_Timer;
    enum { IDLE_INTERVAL = 4000, MUTE_SECONDS = 600 };

    QElapsedTimer m_StartRequested;
    QElapsedTimer m_StopRequested;
    int m_AgentMisses = 0;
    QNetworkAccessManager m_Nam;
    QPointer<QNetworkReply> m_ClientsReply;
    QPointer<QNetworkReply> m_PendingReply;
};
