#pragma once

#include "nvcomputer.h"
#include "nvaddress.h"

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantList>
#include <QElapsedTimer>
#include <QHash>
#include <QStringList>
#include <QVector>

class ComputerManager;
class ComputerSeeker;
class Session;
class AuthClient;

// BoxoLight: the whole "type an address, confirm the PIN, see the desktop" flow
// in one object. It adds the host, pairs with it if needed, picks the desktop
// app on its own and hands a ready-to-start Session to the UI.
class QuickConnect : public QObject
{
    Q_OBJECT

public:
    enum State {
        Idle,
        Connecting,
        Pairing,
        Authorizing,    // the host asks its user, or wants a code or a password from us
        Starting,
        Failed,
    };
    Q_ENUM(State)

    explicit QuickConnect(QObject* parent = nullptr);

    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString pin READ pin NOTIFY stateChanged)
    Q_PROPERTY(QString hostName READ hostName NOTIFY stateChanged)
    Q_PROPERTY(QString hostAddress READ hostAddress NOTIFY stateChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY stateChanged)
    Q_PROPERTY(QString lastAddress READ lastAddress CONSTANT)
    // Authorizing: what can be typed ("code", "password", "totp"), whether
    // somebody at the host may simply say yes, and what went wrong last time
    Q_PROPERTY(QStringList authKinds READ authKinds NOTIFY stateChanged)
    Q_PROPERTY(bool authWait READ authWait NOTIFY stateChanged)
    Q_PROPERTY(QString authError READ authError NOTIFY stateChanged)
    // Pairing: the host types the number in by itself, nothing to show
    Q_PROPERTY(bool silentPairing READ silentPairing NOTIFY stateChanged)

    QStringList authKinds() const { return m_AuthKinds; }
    bool authWait() const { return m_AuthWait; }
    QString authError() const { return m_AuthError; }
    bool silentPairing() const { return m_SilentPairing; }
    // Cancel still stops what is going on. It does not once the window of
    // the connection has begun to open the desktop, nor when that window
    // cannot hear us at all: then there is nothing to offer.
    Q_PROPERTY(bool cancellable READ cancellable NOTIFY stateChanged)
    bool cancellable() const
    {
        return !(m_State == Starting && m_HandedOver && (m_HandoverCommitted || m_HandoverId.isEmpty()));
    }
    Q_INVOKABLE void submitAuth(QString kind, QString text);

    // Hosts we have connected to, most recent first. Each entry is a map with
    // "address", "name" (what the host calls itself), "alias" (what the user
    // calls it), "title" (the one to show), "favorite", "lastUsed" (ms since
    // epoch) and "online" (0 - not known yet, 1 - answers, 2 - doesn't).
    Q_PROPERTY(QVariantList hosts READ hosts NOTIFY hostsChanged)

    Q_INVOKABLE void setFavorite(QString address, bool favorite);
    Q_INVOKABLE void removeHost(QString address);
    Q_INVOKABLE void renameHost(QString address, QString alias);
    // Picks up what other BoxoLight processes saved and checks who is online
    Q_INVOKABLE void refreshHosts();
    QVariantList hosts() const;

    Q_INVOKABLE void connectTo(ComputerManager* manager, QString address);
    Q_INVOKABLE void cancel();
    // Main window: a window of a connection tells how it is doing - "alive",
    // "launching", "started", "shown", "failed" (with the text of the error)
    // or "handback" (the host does not let it in: ask it once more). The
    // answer goes back to that window: "ok", "stop" (Cancel was pressed
    // here) or "unknown" (not ours: it has to speak for itself).
    Q_INVOKABLE QString sessionNotice(QString id, QString what, QString text);

    State state() const { return m_State; }
    QString pin() const { return m_Pin; }
    QString hostName() const { return m_HostName; }
    QString hostAddress() const { return m_HostAddress; }
    QString errorText() const { return m_ErrorText; }
    QString lastAddress() const;

signals:
    void stateChanged();
    void hostsChanged();
    void sessionCreated(QString appName, Session* session, bool isResume);
    // Main window: an error or a question has come that the user did not
    // see happen (the window may be in the tray or on another page)
    void attentionNeeded();

private slots:
    void onComputerFound(QSharedPointer<NvComputer> computer);
    void onComputerUpdated(QSharedPointer<NvComputer> computer);
    void onComputerAddCompleted(QVariant success, QVariant detectedPortBlocking);
    void onPairingCompleted(QSharedPointer<NvComputer> computer, QString error);
    void onTimeout();
    void onPairingWatchdog();

private:
    void setState(State state);
    void loadHosts();
    void saveHosts();
    void rememberHost(QString address, QString name);
    void fail(QString text);
    void beginConnecting(QString address);
    void startSeeking();
    void probeKnownHost();
    QVector<QSharedPointer<NvComputer>> knownHostsAt(const NvAddress& target) const;
    void forgetAndSeekAgain(NvAddress target, QString reason);
    bool handBack();
    bool retryPairing();
    void failSilentPairing();
    void detachHandover();
    void tellToStop(QString id);
    void endHandover();
    void showSessionError(QString text);
    void stopSeeking();
    void stopAppPolling();
    void beginPairing();
    void legacyPairing();
    void dropAuth();
    void startPairing();
    void beginLaunch();
    bool tryLaunch();

    State m_State;
    QString m_Address;
    QString m_Pin;
    QString m_HostName;
    QString m_HostAddress;
    QString m_ErrorText;
    QPointer<ComputerManager> m_Manager;
    ComputerSeeker* m_Seeker;
    QSharedPointer<NvComputer> m_Computer;
    QTimer m_Timeout;
    bool m_PollingStarted;
    bool m_HandedOver = false;
    AuthClient* m_Auth = nullptr;
    QStringList m_AuthKinds;
    bool m_AuthWait = false;
    QString m_AuthError;
    bool m_SilentPairing = false;
    quint64 m_Attempt = 0;
    QVariantList m_Hosts;
    QHash<QString, int> m_Online;
    QByteArray m_LoadedHosts;
    // A pairing attempt can't be aborted once the host is waiting for the PIN, so
    // a cancelled one is remembered and picked up again instead of starting over.
    QSharedPointer<NvComputer> m_PendingPairComputer;
    QString m_PendingPairPin;
    QElapsedTimer m_PairingTimer;

    // The quiet retries of a pairing the host does by itself
    QTimer m_PairingWatchdog;
    QTimer m_RetryTimer;
    int m_PairRetries = 0;
    QElapsedTimer m_FirstGrant;
    int m_HostVersion = 0;
    // What really went wrong with the pairing, for the journal
    QString m_PairDetail;

    // For the log: since connectTo
    QElapsedTimer m_ConnectTimer;

    // Main window: the window of the connection we wait for, by the name it
    // signs its notices with (empty: it cannot reach us, see BoxoShell)
    QString m_HandoverId;
    QElapsedTimer m_HandoverSeen;
    // It has gone too far to be stopped
    bool m_HandoverCommitted = false;
    // A window we stopped waiting for though it had not said how it ended:
    // it went silent, or Cancel came too late to stop it
    QString m_DetachedId;
    QString m_DetachedAddress;
    bool m_DetachedCommitted = false;
    QElapsedTimer m_DetachedSeen;
    // Failed only because that window went silent
    bool m_HandoverLost = false;
    // Windows cancelled in time: told to stop when they call
    QStringList m_StoppedIds;
    // How many times the window of the connection has given it back
    int m_Bounces = 0;
    // Main window: the connection has been in a window of its own since the
    // user asked for it. The user watches that, or nothing at all: what
    // ends up here after it has to call for attention (see setState).
    bool m_Unwatched = false;
};
