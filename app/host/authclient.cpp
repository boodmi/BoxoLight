#include "authclient.h"
#include "hostsecurity.h"

#include <QJsonDocument>
#include <QSettings>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QSysInfo>
#include <QtEndian>

AuthClient::AuthClient(QObject* parent)
    : QObject(parent)
{
}

AuthClient::~AuthClient()
{
}

void AuthClient::start(QString host, int port, QByteArray certPem, QByteArray keyPem, bool knowsHost)
{
    QSslCertificate certificate(certPem);
    m_OwnFingerprint = HostSecurity::fingerprint(certificate).toLatin1();
    m_Started.start();
    qInfo() << "AuthClient: asking" << host << "port" << port << "- paired:" << knowsHost;

    m_Socket = new QSslSocket(this);
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(certificate);
    config.setPrivateKey(QSslKey(keyPem, QSsl::Rsa));
    // The host's certificate is self-signed and, the first time, unknown.
    // Whatever has to stay secret is proven through the key exchange, which
    // takes the certificate we see into account.
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    m_Socket->setSslConfiguration(config);

    connect(m_Socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError>&) {
        m_Socket->ignoreSslErrors();
    });
    connect(m_Socket, &QSslSocket::encrypted, this, [this, knowsHost]() {
        qInfo() << "AuthClient: encrypted after" << m_Started.elapsed() << "ms";
        QJsonObject hello;
        hello["t"] = "auth";
        hello["v"] = 2;
        hello["paired"] = knowsHost;
        hello["name"] = QSysInfo::machineHostName();
        // The name the user gave themselves in the settings, or the system account's
        QString user = QSettings().value("loginname").toString().simplified().left(40);
        if (user.isEmpty()) {
            user = qEnvironmentVariable("USER");
        }
        if (user.isEmpty()) {
            user = qEnvironmentVariable("USERNAME");
        }
        hello["user"] = user;
        send(hello);

        // An agent of an older version says nothing to this
        QTimer::singleShot(3500, this, [this]() {
            if (!m_Answered) {
                fallBack();
            }
        });
    });
    connect(m_Socket, &QSslSocket::readyRead, this, [this]() {
        m_Buffer += m_Socket->readAll();
        while (!m_Finished && m_Buffer.size() >= 8) {
            quint32 headerSize = qFromBigEndian<quint32>(m_Buffer.constData());
            quint32 payloadSize = qFromBigEndian<quint32>(m_Buffer.constData() + 4);
            if (headerSize > 65536 || payloadSize != 0) {
                fallBack();
                return;
            }
            if (m_Buffer.size() < 8 + (qsizetype)headerSize) {
                return;
            }
            QJsonObject message = QJsonDocument::fromJson(m_Buffer.mid(8, headerSize)).object();
            m_Buffer.remove(0, 8 + headerSize);
            onFrame(message);
        }
    });
    connect(m_Socket, &QSslSocket::disconnected, this, [this]() { fallBack(); });
    connect(m_Socket, &QSslSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) { fallBack(); });

    // Nobody listening behind a firewall looks like silence
    QTimer::singleShot(2500, this, [this]() {
        if (m_Socket != nullptr && !m_Socket->isEncrypted()) {
            fallBack();
        }
    });

    m_Socket->connectToHostEncrypted(host, port);
}

// The conversation ended, one way or another
void AuthClient::fallBack()
{
    if (m_Finished || m_Granted) {
        return;
    }
    m_Finished = true;
    qInfo() << "AuthClient: the conversation ended:" << (m_Socket != nullptr ? m_Socket->errorString() : QString());
    if (m_Answered) {
        emit denied("lost");
    }
    else {
        emit legacy();
    }
}

void AuthClient::send(const QJsonObject& message)
{
    if (m_Socket == nullptr) {
        return;
    }
    QByteArray header = QJsonDocument(message).toJson(QJsonDocument::Compact);
    char sizes[8];
    qToBigEndian<quint32>((quint32)header.size(), sizes);
    qToBigEndian<quint32>(0, sizes + 4);
    m_Socket->write(sizes, sizeof(sizes));
    m_Socket->write(header);
}

void AuthClient::onFrame(const QJsonObject& message)
{
    QString type = message["t"].toString();
    qInfo() << "AuthClient: the host says" << type << "after" << m_Started.elapsed() << "ms";

    if (type == "legacy") {
        fallBack();
    }
    else if (type == "challenge") {
        m_Answered = true;
        m_Nonce = message["nonce"].toString().toLatin1();
        m_Methods = message["methods"].toArray();
        m_Wait = message["wait"].toBool();
        m_Step = (qint64)message["step"].toDouble();
        m_Kinds.clear();
        for (const QJsonValue& method : std::as_const(m_Methods)) {
            QString kind = method["id"].toString().section('-', 0, 0);
            if (!m_Kinds.contains(kind)) {
                m_Kinds << kind;
            }
        }
        emit challenged();
    }
    else if (type == "granted") {
        m_Answered = true;
        m_Granted = true;
        m_Pake.reset();
        // Hosts say which version of this conversation they speak since 3
        m_HostVersion = message["v"].toInt();
        // A host older than this scheme always wants the pairing
        bool needsPairing = message["pair"].toBool(true);
        qInfo() << "AuthClient: let in, pairing needed:" << needsPairing << "host version:" << m_HostVersion;
        emit granted(needsPairing);
    }
    else if (type == "paired") {
        // How the pairing went is told by the pairing itself. This is for
        // the log only: a host before version 3 may say "no" while its
        // engine is still at it.
        qInfo() << "AuthClient: the host reports the pairing as" << (message["ok"].toBool() ? "done" : "not done");
    }
    else if (type == "denied") {
        m_Answered = true;
        m_Finished = true;
        qInfo() << "AuthClient: turned away:" << message["reason"].toString();
        emit denied(message["reason"].toString());
    }
    else if (type == "pake" && m_Pake) {
        QByteArray context = "BoxoLight auth 1|" + m_OwnFingerprint + "|" +
                HostSecurity::fingerprint(m_Socket->peerCertificate()).toLatin1() + "|" +
                m_Nonce + "|" + m_Current.method.toLatin1();

        if (m_Pake->finish(QByteArray::fromBase64(message["y"].toString().toLatin1()), context) &&
                m_Pake->confirmation(true) == QByteArray::fromBase64(message["confirm"].toString().toLatin1())) {
            // The host knows the same secret; now it learns that we do
            QJsonObject reply;
            reply["t"] = "confirm";
            reply["mac"] = QString::fromLatin1(m_Pake->confirmation(false).toBase64());
            send(reply);
        }
        else {
            tryNext();
        }
    }
    else if (type == "wrong") {
        tryNext();
    }
}

void AuthClient::submit(QString kind, QString text)
{
    if (m_Finished || m_Granted) {
        return;
    }

    m_Kind = kind;
    m_Text = text.trimmed();
    m_Candidates.clear();
    for (const QJsonValue& method : std::as_const(m_Methods)) {
        QString id = method["id"].toString();
        if (id.section('-', 0, 0) != kind) {
            continue;
        }
        if (kind == "totp") {
            // The clocks of the phone and of the host may be a step apart
            m_Candidates.append({ id, m_Step });
            m_Candidates.append({ id, m_Step - 1 });
            m_Candidates.append({ id, m_Step + 1 });
        }
        else {
            m_Candidates.append({ id, 0 });
        }
    }
    tryNext();
}

void AuthClient::tryNext()
{
    m_Pake.reset();
    if (m_Finished || m_Granted) {
        return;
    }
    if (m_Candidates.isEmpty()) {
        if (!m_Kind.isEmpty()) {
            QString kind = m_Kind;
            m_Kind.clear();
            emit wrong(kind);
        }
        return;
    }

    m_Current = m_Candidates.takeFirst();

    QByteArray secret;
    if (m_Kind == "code") {
        QString digits = m_Text;
        digits.remove(' ');
        secret = "code:" + digits.toLatin1();
    }
    else if (m_Kind == "password") {
        for (const QJsonValue& method : std::as_const(m_Methods)) {
            if (method["id"].toString() == m_Current.method) {
                secret = HostSecurity::passwordSecret(m_Text, method["salt"].toString(), method["iter"].toInt());
            }
        }
    }
    else {
        QString digits = m_Text;
        digits.remove(' ');
        secret = "totp:" + digits.toLatin1();
    }

    m_Pake = std::make_unique<HostSecurity::Pake>(false);
    QByteArray ours = secret.isEmpty() ? QByteArray() : m_Pake->start(secret);
    if (ours.isEmpty()) {
        tryNext();
        return;
    }

    QJsonObject message;
    message["t"] = "pake";
    message["method"] = m_Current.method;
    message["x"] = QString::fromLatin1(ours.toBase64());
    message["step"] = (double)m_Current.step;
    send(message);
}

void AuthClient::sendPin(QString pin)
{
    QJsonObject message;
    message["t"] = "pin";
    message["pin"] = pin;
    send(message);
    qInfo() << "AuthClient: the number for the pairing is sent," << m_Started.elapsed() << "ms";
}
