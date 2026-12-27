#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <memory>

class QSslSocket;

namespace HostSecurity { class Pake; }

// BoxoLight: the connecting side of "may I come in?". Asks the agent on the
// host, then waits for the user there to say yes or proves that it knows the
// code from the host's screen, the password or the authenticator code.
class AuthClient : public QObject
{
    Q_OBJECT

public:
    explicit AuthClient(QObject* parent = nullptr);
    ~AuthClient();

    // knowsHost: we have kept the certificate of this host from a pairing
    void start(QString host, int port, QByteArray certPem, QByteArray keyPem, bool knowsHost);

    // What can be typed here: "code", "password", "totp"
    QStringList kinds() const { return m_Kinds; }
    // Somebody at the host is being asked and may simply say yes
    bool waitsForUser() const { return m_Wait; }

    void submit(QString kind, QString text);

    // After granted(): the number of the engine's pairing, typed in there for us
    void sendPin(QString pin);

    // After granted(): the version of this conversation the host speaks.
    // 0 for the hosts that do not say (before 3).
    int hostVersion() const { return m_HostVersion; }

signals:
    // No BoxoLight there (or one that doesn't manage its engine): the old way
    void legacy();
    void challenged();
    // needsPairing: the engine there doesn't know us (yet, or anymore)
    void granted(bool needsPairing);
    void denied(QString reason);
    void wrong(QString kind);

private:
    void send(const QJsonObject& message);
    void onFrame(const QJsonObject& message);
    void tryNext();
    void fallBack();

    struct Candidate {
        QString method;
        qint64 step;
    };

    QSslSocket* m_Socket = nullptr;
    QByteArray m_Buffer;
    QByteArray m_OwnFingerprint;
    QByteArray m_Nonce;
    QJsonArray m_Methods;
    QStringList m_Kinds;
    bool m_Wait = false;
    bool m_Answered = false;    // the host spoke our language
    bool m_Finished = false;
    bool m_Granted = false;
    int m_HostVersion = 0;
    qint64 m_Step = 0;
    QElapsedTimer m_Started;

    QString m_Kind;
    QString m_Text;
    QList<Candidate> m_Candidates;
    Candidate m_Current;
    std::unique_ptr<HostSecurity::Pake> m_Pake;
};
