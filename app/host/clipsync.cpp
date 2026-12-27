#include "clipsync.h"
#include "backend/boxolang.h"

#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMimeData>
#include <QRandomGenerator>
#include <QSet>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QStandardPaths>
#include <QUrl>
#include <QScreen>
#include <QProcess>
#include <QtEndian>

#ifdef Q_OS_WIN32
#include <windows.h>
#include <shlobj.h>
#include <QtGui/qwindowsmimeconverter.h>
#endif

// Marks clipboard contents that we put there ourselves, so they aren't sent back
#define MIME_MARK "application/x-boxolight-remote"
// Files that are still on the other computer
#define MIME_REMOTE_FILES "application/x-boxolight-files"

#define MAX_HEADER_SIZE (32 * 1024 * 1024)
#define MAX_PAYLOAD_SIZE (96 * 1024 * 1024)
#define MAX_TEXT_SIZE (4 * 1024 * 1024)
#define MAX_IMAGE_PIXELS (40 * 1000 * 1000)
#define MAX_OFFER_FILES 50000
#define CHUNK_SIZE (256 * 1024)
#define SEND_WINDOW (4 * 1024 * 1024)

// ---------------------------------------------------------------------------
// Network side
// ---------------------------------------------------------------------------

ClipWorker::ClipWorker(ClipFetchState* fetchState)
    : m_Fetch(fetchState)
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + "/BoxoLight-clip";
    QDir().mkpath(base);

    // Files pasted during earlier sessions are of no use anymore
    QDateTime limit = QDateTime::currentDateTime().addDays(-1);
    const auto oldDirs = QDir(base).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo& info : oldDirs) {
        if (info.lastModified() < limit) {
            QDir(info.absoluteFilePath()).removeRecursively();
        }
    }

    m_ReceiveRoot = base + "/" + QString::number(QCoreApplication::applicationPid()) + "-" +
            QString::number(QRandomGenerator::global()->generate(), 16);
}

ClipWorker::~ClipWorker()
{
    stop();
}

void ClipWorker::startServer(int port, QString certPath, QString keyPath, QString statePath)
{
    stop();

    QFile certFile(certPath);
    QFile keyFile(keyPath);
    if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly)) {
        qWarning() << "Clipboard: can't read the host certificate or key:" << certPath;
        return;
    }

    QSslCertificate certificate(certFile.readAll());
    QSslKey key(keyFile.readAll(), QSsl::Rsa);
    if (certificate.isNull() || key.isNull()) {
        qWarning() << "Clipboard: the host certificate or key is not usable";
        return;
    }

    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(certificate);
    config.setPrivateKey(key);
    // The clients' certificates are self-signed. We ask for one and compare
    // it with the list of paired devices ourselves.
    config.setPeerVerifyMode(QSslSocket::QueryPeer);

    m_IsServer = true;
    m_StatePath = statePath;
    m_Server = new QSslServer(this);
    m_Server->setSslConfiguration(config);
    connect(m_Server, &QSslServer::pendingConnectionAvailable, this, &ClipWorker::onNewConnection);
    connect(m_Server, &QSslServer::sslErrors, this, [](QSslSocket* socket, const QList<QSslError>&) {
        socket->ignoreSslErrors();
    });

    if (!m_Server->listen(QHostAddress::Any, port)) {
        qWarning() << "Clipboard: can't listen on port" << port << m_Server->errorString();
        delete m_Server;
        m_Server = nullptr;
        return;
    }

    qInfo() << "Clipboard: listening on port" << port;
}

void ClipWorker::startClient(QString host, int port, QByteArray certPem, QByteArray keyPem, QByteArray serverCertPem)
{
    stop();

    m_IsServer = false;
    m_Host = host;
    m_Port = port;
    m_ExpectedServerCert = QSslCertificate(serverCertPem);
    m_FailedAttempts = 0;

    m_ClientConfig = QSslConfiguration::defaultConfiguration();
    m_ClientConfig.setLocalCertificate(QSslCertificate(certPem));
    m_ClientConfig.setPrivateKey(QSslKey(keyPem, QSsl::Rsa));

    m_ReconnectTimer = new QTimer(this);
    m_ReconnectTimer->setSingleShot(true);
    connect(m_ReconnectTimer, &QTimer::timeout, this, &ClipWorker::connectToServer);

    connectToServer();
}

void ClipWorker::stop()
{
    if (m_ReconnectTimer != nullptr) {
        delete m_ReconnectTimer;
        m_ReconnectTimer = nullptr;
    }
    dropSocket();
    while (!m_Guests.isEmpty()) {
        closeGuest(m_Guests.begin().key());
    }
    while (!m_Knocks.isEmpty()) {
        closeKnock(m_Knocks.first().socket);
    }
    if (m_Server != nullptr) {
        delete m_Server;
        m_Server = nullptr;
    }
    m_Port = 0;
}

void ClipWorker::connectToServer()
{
    if (m_Port == 0 || m_Socket != nullptr) {
        return;
    }

    QSslSocket* socket = new QSslSocket(this);
    socket->setSslConfiguration(m_ClientConfig);

    // The host's certificate is self-signed too. It's the right host if the
    // certificate is the one we saw when pairing.
    connect(socket, &QSslSocket::sslErrors, this, [this, socket](const QList<QSslError>&) {
        if (!m_ExpectedServerCert.isNull() && socket->peerCertificate() == m_ExpectedServerCert) {
            socket->ignoreSslErrors();
        }
    });
    connect(socket, &QSslSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError) {
        if (socket == m_Socket && !m_Up) {
            dropSocket();
            m_FailedAttempts++;
            if (m_ReconnectTimer != nullptr) {
                // The computer on the other side may have no agent at all
                // (plain Sunshine), so don't be pushy.
                m_ReconnectTimer->start(m_FailedAttempts < 5 ? 3000 : 20000);
            }
        }
    });

    adoptSocket(socket);
    socket->connectToHostEncrypted(m_Host, m_Port);
}

void ClipWorker::onNewConnection()
{
    while (m_Server != nullptr && m_Server->hasPendingConnections()) {
        QSslSocket* socket = qobject_cast<QSslSocket*>(m_Server->nextPendingConnection());
        if (socket == nullptr) {
            continue;
        }

        // A paired device may come to share the clipboard. Anybody may ask to
        // have its own leftovers of a pairing cleaned up ("forget"), which is
        // all a stranger gets, and only a few of them wait at a time.
        bool known = peerAllowed(socket->peerCertificate());
        int strangers = 0;
        for (const Knock& knock : std::as_const(m_Knocks)) {
            strangers += knock.known ? 0 : 1;
        }
        if (socket->peerCertificate().isNull() || (!known && strangers >= MAX_STRANGERS)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }

        socket->setParent(this);
        m_Knocks.append({ socket, known });
        connect(socket, &QSslSocket::readyRead, this, [this, socket]() { onKnock(socket, false); });
        connect(socket, &QSslSocket::disconnected, this, [this, socket]() { closeKnock(socket); });
        // Versions before 1.1 say nothing first
        QTimer::singleShot(known ? 700 : 1500, socket, [this, socket]() { onKnock(socket, true); });
        onKnock(socket, false);
    }
}

void ClipWorker::closeKnock(QSslSocket* socket)
{
    for (int i = 0; i < m_Knocks.size(); i++) {
        if (m_Knocks[i].socket == socket) {
            m_Knocks.removeAt(i);
            break;
        }
    }
    for (auto it = m_Forgets.begin(); it != m_Forgets.end(); ) {
        it = it.value() == socket ? m_Forgets.erase(it) : std::next(it);
    }
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
}

// The first frame of a new connection tells what it came for
void ClipWorker::onKnock(QSslSocket* socket, bool timedOut)
{
    int index = -1;
    for (int i = 0; i < m_Knocks.size(); i++) {
        if (m_Knocks[i].socket == socket) {
            index = i;
        }
    }
    if (index < 0) {
        return;
    }
    bool known = m_Knocks[index].known;

    QString type;
    bool decided = timedOut;
    qint64 frameSize = 0;
    QByteArray head = socket->peek(8 + 256);
    if (head.size() >= 8) {
        quint32 headerSize = qFromBigEndian<quint32>(head.constData());
        quint32 payloadSize = qFromBigEndian<quint32>(head.constData() + 4);
        if (headerSize > 256 || payloadSize != 0) {
            // Something bigger than a greeting: regular traffic
            decided = true;
        }
        else if (head.size() >= 8 + (qsizetype)headerSize) {
            type = QJsonDocument::fromJson(head.mid(8, headerSize)).object()["t"].toString();
            frameSize = 8 + headerSize;
            decided = true;
        }
    }
    if (!decided) {
        return;
    }

    if (type == "auth") {
        int total = m_Guests.size();
        int sameAddress = 0;
        for (const Guest& guest : std::as_const(m_Guests)) {
            sameAddress += guest.socket->peerAddress() == socket->peerAddress() ? 1 : 0;
        }
        m_Knocks.removeAt(index);
        socket->disconnect(this);
        if (total >= MAX_GUESTS || sameAddress >= MAX_GUESTS_PER_ADDRESS) {
            socket->abort();
            socket->deleteLater();
            return;
        }

        quint64 id = ++m_ForgetSeq;
        m_Guests[id] = { socket, QByteArray() };
        connect(socket, &QSslSocket::readyRead, this, [this, id]() { onGuestRead(id); });
        connect(socket, &QSslSocket::disconnected, this, [this, id]() { closeGuest(id); });
        // Nobody takes longer than this to answer a request
        QTimer::singleShot(200000, socket, [this, id]() { closeGuest(id); });
        onGuestRead(id);
        return;
    }

    if (type == "forget") {
        if (m_Knocks[index].asked) {
            return;
        }
        m_Knocks[index].asked = true;
        socket->read(frameSize);

        quint64 id = ++m_ForgetSeq;
        m_Forgets[id] = socket;
        qInfo() << "Clipboard:" << socket->peerAddress().toString() << "asks to be forgotten before pairing again";
        emit forgetRequested(id, socket->peerCertificate().toPem(), socket->peerAddress().toString(), known);

        // Whoever handles it answers through finishForget(); don't wait forever
        QTimer::singleShot(6000, socket, [this, socket]() { closeKnock(socket); });
        return;
    }

    if (m_Knocks[index].asked) {
        return;
    }
    m_Knocks.removeAt(index);
    socket->disconnect(this);

    if (!known) {
        qWarning() << "Clipboard: refused" << socket->peerAddress().toString() << "- not a paired device";
        socket->abort();
        socket->deleteLater();
        return;
    }

    qInfo() << "Clipboard: connected" << socket->peerAddress().toString();
    emit linkPeer(socket->peerCertificate().toPem(), socket->peerAddress().toString());

    // One controlling device at a time: the newest wins. The previous
    // one is told so and doesn't come back to fight for the place.
    if (m_Socket != nullptr && m_Up) {
        QJsonObject bye;
        bye["t"] = "bye";
        sendFrame(bye);

        // Let the goodbye reach it before the connection goes away
        QSslSocket* previous = m_Socket;
        m_Socket = nullptr;
        previous->disconnect(this);
        connect(previous, &QSslSocket::disconnected, previous, &QObject::deleteLater);
        previous->disconnectFromHost();
    }
    dropSocket();
    adoptSocket(socket);
    onEncrypted();

    // What came while we were making up our mind
    if (m_Socket == socket) {
        m_Buffer += socket->readAll();
        processBuffer();
    }
}

void ClipWorker::onGuestRead(quint64 id)
{
    auto it = m_Guests.find(id);
    if (it == m_Guests.end()) {
        return;
    }
    QSslSocket* socket = it->socket;
    it->buffer += socket->readAll();

    for (;;) {
        it = m_Guests.find(id);
        if (it == m_Guests.end() || it->buffer.size() < 8) {
            return;
        }
        quint32 headerSize = qFromBigEndian<quint32>(it->buffer.constData());
        quint32 payloadSize = qFromBigEndian<quint32>(it->buffer.constData() + 4);
        if (headerSize > 4096 || payloadSize != 0) {
            closeGuest(id);
            return;
        }
        if (it->buffer.size() < 8 + (qsizetype)headerSize) {
            return;
        }
        QJsonObject message = QJsonDocument::fromJson(it->buffer.mid(8, headerSize)).object();
        it->buffer.remove(0, 8 + headerSize);
        emit guestMessage(id, message, socket->peerCertificate().toPem(), socket->peerAddress().toString());
    }
}

void ClipWorker::closeGuest(quint64 id)
{
    auto it = m_Guests.find(id);
    if (it == m_Guests.end()) {
        return;
    }
    QSslSocket* socket = it->socket;
    m_Guests.erase(it);
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    emit guestClosed(id);
}

void ClipWorker::guestSend(quint64 id, QJsonObject message, bool close)
{
    auto it = m_Guests.find(id);
    if (it == m_Guests.end()) {
        return;
    }
    QSslSocket* socket = it->socket;

    QByteArray header = QJsonDocument(message).toJson(QJsonDocument::Compact);
    char sizes[8];
    qToBigEndian<quint32>((quint32)header.size(), sizes);
    qToBigEndian<quint32>(0, sizes + 4);
    socket->write(sizes, sizeof(sizes));
    socket->write(header);
    socket->flush();

    if (close) {
        // Let it read the answer first
        m_Guests.erase(it);
        socket->disconnect(this);
        connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
        QTimer::singleShot(3000, socket, [socket]() { socket->abort(); socket->deleteLater(); });
        socket->disconnectFromHost();
        emit guestClosed(id);
    }
}

void ClipWorker::finishForget(quint64 id)
{
    QSslSocket* socket = m_Forgets.take(id);
    if (socket == nullptr) {
        return;
    }

    QByteArray header = "{\"t\":\"forgot\"}";
    char sizes[8];
    qToBigEndian<quint32>((quint32)header.size(), sizes);
    qToBigEndian<quint32>(0, sizes + 4);
    socket->write(sizes, sizeof(sizes));
    socket->write(header);
    socket->flush();
    socket->disconnectFromHost();
}

bool ClipWorker::peerAllowed(const QSslCertificate& certificate)
{
    if (certificate.isNull()) {
        return false;
    }

    QFile file(m_StatePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Clipboard: can't read the list of paired devices:" << m_StatePath;
        return false;
    }

    const QJsonArray devices = QJsonDocument::fromJson(file.readAll()).object()
            .value("root").toObject().value("named_devices").toArray();
    for (const QJsonValue& value : devices) {
        QJsonObject device = value.toObject();
        QJsonValue enabled = device.value("enabled");
        if ((enabled.isBool() && !enabled.toBool()) || enabled.toString() == "false") {
            continue;
        }
        if (QSslCertificate(device.value("cert").toString().toUtf8()) == certificate) {
            return true;
        }
    }
    return false;
}

void ClipWorker::adoptSocket(QSslSocket* socket)
{
    m_Socket = socket;
    m_Buffer.clear();
    if (!m_IsServer) {
        connect(socket, &QSslSocket::encrypted, this, &ClipWorker::onEncrypted);
    }
    connect(socket, &QSslSocket::readyRead, this, &ClipWorker::onReadyRead);
    connect(socket, &QSslSocket::disconnected, this, &ClipWorker::onDisconnected);
    connect(socket, &QSslSocket::encryptedBytesWritten, this, &ClipWorker::onBytesWritten);
}

void ClipWorker::dropSocket()
{
    bool wasUp = m_Up;

    m_Up = false;
    if (m_Sending) {
        endSending(false);
    }
    if (m_DropReceiving) {
        endDropReceive(false);
    }
    m_Sending = false;
    m_SendFile.close();
    m_Buffer.clear();

    if (m_Socket != nullptr) {
        QSslSocket* socket = m_Socket;
        m_Socket = nullptr;
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }

    // Whoever waits for files should not wait forever
    finishFetch(false);

    if (wasUp) {
        emit linkChanged(false);
    }
}

void ClipWorker::onEncrypted()
{
    if (m_Socket == nullptr) {
        return;
    }

    if (!m_IsServer) {
        if (m_ExpectedServerCert.isNull() || m_Socket->peerCertificate() != m_ExpectedServerCert) {
            qWarning() << "Clipboard: the host showed a certificate we don't know";
            dropSocket();
            return;
        }
        qInfo() << "Clipboard: connected to" << m_Host;

        // Tells the agent right away that this is a regular connection
        QJsonObject hello;
        hello["t"] = "hello";
        sendFrame(hello);
    }

    m_Up = true;
    m_FailedAttempts = 0;
    m_RemoteSeq = 0;
    m_RemoteOffer = QJsonObject();
    emit linkChanged(true);

    // What was copied before we connected is still what's on the clipboard
    if (!m_LastOfferHeader.isEmpty()) {
        sendFrame(m_LastOfferHeader, m_LastOfferPayload);
    }
}

void ClipWorker::onDisconnected()
{
    if (sender() != m_Socket) {
        return;
    }

    qInfo() << "Clipboard: disconnected";
    dropSocket();

    if (m_ReconnectTimer != nullptr) {
        m_ReconnectTimer->start(3000);
    }
}

void ClipWorker::sendFrame(const QJsonObject& header, const QByteArray& payload)
{
    if (m_Socket == nullptr) {
        return;
    }

    QByteArray headerBytes = QJsonDocument(header).toJson(QJsonDocument::Compact);
    char sizes[8];
    qToBigEndian<quint32>((quint32)headerBytes.size(), sizes);
    qToBigEndian<quint32>((quint32)payload.size(), sizes + 4);

    m_Socket->write(sizes, sizeof(sizes));
    m_Socket->write(headerBytes);
    if (!payload.isEmpty()) {
        m_Socket->write(payload);
    }
}

void ClipWorker::onReadyRead()
{
    if (sender() != m_Socket || m_Socket == nullptr) {
        return;
    }

    m_Buffer += m_Socket->readAll();
    processBuffer();
}

void ClipWorker::processBuffer()
{
    for (;;) {
        if (m_Buffer.size() < 8) {
            return;
        }

        quint32 headerSize = qFromBigEndian<quint32>(m_Buffer.constData());
        quint32 payloadSize = qFromBigEndian<quint32>(m_Buffer.constData() + 4);
        if (headerSize > MAX_HEADER_SIZE || payloadSize > MAX_PAYLOAD_SIZE) {
            qWarning() << "Clipboard: bad frame, closing";
            dropSocket();
            return;
        }

        qsizetype total = 8 + (qsizetype)headerSize + (qsizetype)payloadSize;
        if (m_Buffer.size() < total) {
            return;
        }

        QJsonObject header = QJsonDocument::fromJson(m_Buffer.mid(8, headerSize)).object();
        QByteArray payload = m_Buffer.mid(8 + headerSize, payloadSize);
        m_Buffer.remove(0, total);

        handleFrame(header, payload);

        if (m_Socket == nullptr) {
            return;
        }
    }
}

// Makes one name of a path from the other computer harmless
static QString cleanPart(QString part)
{
    static const QSet<QString> k_Reserved = {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };

    for (QChar& ch : part) {
        if (ch.unicode() < 32 || QStringLiteral("/\\:*?\"<>|").contains(ch)) {
            ch = '_';
        }
    }
    while (part.endsWith('.') || part.endsWith(' ')) {
        part.chop(1);
    }
    if (part.isEmpty() || part == "..") {
        part = "_";
    }
    if (k_Reserved.contains(part.section('.', 0, 0).toUpper())) {
        part.prepend('_');
    }
    return part;
}

// Turns a path from the other computer into a safe one under our download directory
QString ClipWorker::receivePath(const QString& rel)
{
    QStringList clean;
    const QStringList parts = rel.split('/', Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        clean << cleanPart(part);
    }

    if (clean.isEmpty()) {
        return QString();
    }
    if (m_DropReceiving) {
        // Names already taken in the Downloads folder were replaced. Nothing
        // but what was announced goes there.
        if (m_DropDir.isEmpty() || !m_DropNames.contains(clean[0])) {
            return QString();
        }
        clean[0] = m_DropNames.value(clean[0]);
        return m_DropDir + "/" + clean.join('/');
    }
    if (m_ReceiveDir.isEmpty()) {
        return QString();
    }
    return m_ReceiveDir + "/" + clean.join('/');
}

void ClipWorker::handleFrame(const QJsonObject& header, const QByteArray& payload)
{
    QString type = header["t"].toString();

    if (type == "c") {
        // A piece of the file being received
        if (m_ReceiveFile.isOpen()) {
            qint64 take = qMin<qint64>(payload.size(), m_ReceiveLeft);
            m_ReceiveLeft -= take;
            if (take > 0 && m_ReceiveFile.write(payload.constData(), take) != take) {
                qWarning() << "Clipboard: can't write" << m_ReceiveFile.fileName();
                m_ReceiveFile.close();
                if (m_DropReceiving) {
                    endDropReceive(false);
                }
                else {
                    finishFetch(false);
                }
                return;
            }
            QMutexLocker lock(&m_Fetch->mutex);
            m_Fetch->bytesDone += take;
        }
    }
    else if (type == "clip") {
        // Whoever is downloading the previous offer won't get the rest of it
        finishFetch(false);
        m_RemoteSeq = (quint64)header["seq"].toDouble();
        m_RemoteOffer = header;
        qInfo() << "Clipboard: remote" << header["kind"].toString() << "offered";
        emit offerReceived(header, payload);
    }
    else if (type == "get") {
        quint64 seq = (quint64)header["seq"].toDouble();
        if (seq != m_LocalSeq || m_LocalFiles.isEmpty() || m_Sending) {
            QJsonObject reply;
            reply["t"] = "err";
            reply["seq"] = (double)seq;
            sendFrame(reply);
            return;
        }

        qInfo() << "Clipboard: sending" << m_LocalFiles.size() << "item(s)";
        startSending(false, seq);
    }
    else if (type == "drop") {
        // The other side pushes files to us. Only the computer being
        // controlled takes them.
        quint64 seq = (quint64)header["seq"].toDouble();
        bool busy;
        {
            QMutexLocker lock(&m_Fetch->mutex);
            busy = m_Fetch->status == ClipFetchState::Running;
        }
        if (!m_IsServer || m_DropReceiving || busy) {
            QJsonObject reply;
            reply["t"] = "err";
            reply["seq"] = (double)seq;
            reply["drop"] = true;
            sendFrame(reply);
            return;
        }

        m_DropDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        if (m_DropDir.isEmpty()) {
            m_DropDir = QDir::homePath();
        }
        m_DropDir += "/BoxoLight";
        QDir().mkpath(m_DropDir);

        m_DropNames.clear();
        const QJsonArray top = header["top"].toArray();
        for (const QJsonValue& value : top) {
            QString name = cleanPart(value.toString());
            QFileInfo info(name);
            QString unique = name;
            for (int n = 2; QFileInfo::exists(m_DropDir + "/" + unique) && n < 1000; n++) {
                unique = info.completeBaseName() + " (" + QString::number(n) + ")" +
                        (info.suffix().isEmpty() ? "" : "." + info.suffix());
            }
            m_DropNames[name] = unique;
        }

        m_DropOffer = header;
        m_DropRemoteSeq = seq;
        m_DropReceiving = true;
        m_ReceiveFile.close();
        {
            QMutexLocker lock(&m_Fetch->mutex);
            m_Fetch->dropActive = true;
            m_Fetch->bytesDone = 0;
            m_Fetch->bytesTotal = (qint64)header["total"].toDouble();
        }

        qInfo() << "Clipboard: receiving" << top.size() << "dropped item(s) into" << m_DropDir;

        QJsonObject request;
        request["t"] = "dget";
        request["seq"] = (double)seq;
        sendFrame(request);
    }
    else if (type == "dget") {
        quint64 seq = (quint64)header["seq"].toDouble();
        if (seq != m_DropSeq || m_DropFiles.isEmpty() || m_Sending) {
            QJsonObject reply;
            reply["t"] = "err";
            reply["seq"] = (double)seq;
            reply["drop"] = true;
            sendFrame(reply);
            emit dropSent(false);
            return;
        }
        startSending(true, seq);
    }
    else if (type == "cmd") {
        if (m_IsServer) {
            emit commandReceived(header["cmd"].toString());
        }
    }
    else if (type == "info") {
        if (!m_IsServer) {
            QMutexLocker lock(&m_Fetch->mutex);
            m_Fetch->peerScreens = header["screens"].toInt();
            m_Fetch->peerScreen = QSize(header["width"].toInt(), header["height"].toInt());
            m_Fetch->peerPrivacy = header.contains("privacy") ? (header["privacy"].toBool() ? 1 : 0) : -1;
        }
    }
    else if (type == "fstart") {
        m_ReceiveFile.close();

        bool drop = header["drop"].toBool();
        if (drop != m_DropReceiving ||
                (quint64)header["seq"].toDouble() != (drop ? m_DropRemoteSeq : m_RemoteSeq)) {
            return;
        }
        // Files arrive only when we have asked for them
        if (!drop && !m_FetchActive) {
            return;
        }

        QJsonObject entry = (drop ? m_DropOffer : m_RemoteOffer)["files"].toArray().at(header["id"].toInt(-1)).toObject();
        QString path = receivePath(entry["n"].toString());
        if (path.isEmpty()) {
            return;
        }

        if (entry["d"].toBool()) {
            QDir().mkpath(path);
        }
        else {
            QDir().mkpath(QFileInfo(path).absolutePath());
            m_ReceiveFile.setFileName(path);
            m_ReceiveLeft = (qint64)entry["s"].toDouble();
            if (!m_ReceiveFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                qWarning() << "Clipboard: can't create" << path;
                if (drop) {
                    endDropReceive(false);
                }
                else {
                    finishFetch(false);
                }
            }
        }
    }
    else if (type == "done") {
        if (header["drop"].toBool()) {
            if (m_DropReceiving && (quint64)header["seq"].toDouble() == m_DropRemoteSeq) {
                endDropReceive(true);
            }
        }
        else if ((quint64)header["seq"].toDouble() == m_RemoteSeq) {
            finishFetch(true);
        }
    }
    else if (type == "err") {
        if (header["drop"].toBool()) {
            if (m_DropReceiving) {
                endDropReceive(false);
            }
            else {
                // The other side didn't take what we dropped
                if (m_Sending && m_SendIsDrop) {
                    endSending(false);
                }
                else {
                    emit dropSent(false);
                }
            }
        }
        else {
            finishFetch(false);
        }
    }
    else if (type == "bye") {
        qInfo() << "Clipboard: another device took over";
        if (m_ReconnectTimer != nullptr) {
            delete m_ReconnectTimer;
            m_ReconnectTimer = nullptr;
        }
        dropSocket();
    }
}

void ClipWorker::onBytesWritten()
{
    if (sender() == m_Socket) {
        pumpSend();
    }
}

void ClipWorker::startSending(bool drop, quint64 seq)
{
    m_Sending = true;
    m_SendIsDrop = drop;
    m_SendSeq = seq;
    m_SendIndex = 0;
    m_SendFile.close();

    qint64 total = 0;
    for (const LocalFile& file : drop ? m_DropFiles : m_LocalFiles) {
        total += file.size;
    }
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendActive = true;
        m_Fetch->sendDone = 0;
        m_Fetch->sendTotal = total;
    }
    pumpSend();
}

void ClipWorker::endSending(bool ok)
{
    bool drop = m_SendIsDrop;
    m_Sending = false;
    m_SendFile.close();
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendActive = false;
    }
    if (drop) {
        m_DropFiles.clear();
        emit dropSent(ok);
    }
}

void ClipWorker::endDropReceive(bool ok)
{
    m_ReceiveFile.close();
    m_DropReceiving = false;
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->dropActive = false;
    }

    if (ok) {
        qInfo() << "Clipboard: dropped files received";
        emit dropReceived(QDir::toNativeSeparators(m_DropDir), m_DropOffer["top"].toArray().size());
    }
    else {
        qWarning() << "Clipboard: receiving dropped files failed";
    }
    m_DropOffer = QJsonObject();
}

void ClipWorker::pumpSend()
{
    while (m_Sending && m_Socket != nullptr &&
           m_Socket->bytesToWrite() + m_Socket->encryptedBytesToWrite() < SEND_WINDOW) {
        const QVector<LocalFile>& list = m_SendIsDrop ? m_DropFiles : m_LocalFiles;

        if (!m_SendFile.isOpen()) {
            if (m_SendIndex >= list.size()) {
                QJsonObject done;
                done["t"] = "done";
                done["seq"] = (double)m_SendSeq;
                if (m_SendIsDrop) {
                    done["drop"] = true;
                }
                sendFrame(done);
                qInfo() << "Clipboard: sent everything";
                endSending(true);
                return;
            }

            const LocalFile& file = list[m_SendIndex];

            QJsonObject start;
            start["t"] = "fstart";
            start["seq"] = (double)m_SendSeq;
            start["id"] = m_SendIndex;
            if (m_SendIsDrop) {
                start["drop"] = true;
            }

            if (file.dir) {
                sendFrame(start);
                m_SendIndex++;
                continue;
            }

            m_SendFile.setFileName(file.path);
            if (!m_SendFile.open(QIODevice::ReadOnly)) {
                qWarning() << "Clipboard: can't read" << file.path;
                QJsonObject error;
                error["t"] = "err";
                error["seq"] = (double)m_SendSeq;
                if (m_SendIsDrop) {
                    error["drop"] = true;
                }
                sendFrame(error);
                endSending(false);
                return;
            }
            sendFrame(start);
        }

        QByteArray chunk = m_SendFile.read(CHUNK_SIZE);
        if (chunk.isEmpty()) {
            m_SendFile.close();
            m_SendIndex++;
            continue;
        }

        QJsonObject piece;
        piece["t"] = "c";
        sendFrame(piece, chunk);

        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendDone += chunk.size();
    }
}

void ClipWorker::sendOffer(QJsonObject header, QByteArray payload)
{
    if (m_Sending && !m_SendIsDrop) {
        // The files being pasted on the other side are not on our clipboard anymore
        QJsonObject reply;
        reply["t"] = "err";
        reply["seq"] = (double)m_SendSeq;
        sendFrame(reply);
        endSending(false);
        m_Sending = false;
        m_SendFile.close();
    }

    m_LocalSeq++;
    m_LocalFiles.clear();

    header["t"] = "clip";
    header["seq"] = (double)m_LocalSeq;
    m_LastOfferHeader = header;
    m_LastOfferPayload = payload;

    qInfo() << "Clipboard: local" << header["kind"].toString() << "copied," << (m_Up ? "told the other side" : "not connected");
    if (m_Up) {
        sendFrame(header, payload);
    }
}

bool ClipWorker::collectFiles(const QStringList& paths, QVector<LocalFile>& files, QJsonObject& header)
{
    QJsonArray entries;
    QJsonArray top;
    QSet<QString> usedNames;
    qint64 totalSize = 0;

    auto add = [&](const QString& rel, const QFileInfo& info) {
        LocalFile file;
        file.rel = rel;
        file.path = info.absoluteFilePath();
        file.dir = info.isDir();
        file.size = file.dir ? 0 : info.size();
        files.append(file);
        totalSize += file.size;

        QJsonObject entry;
        entry["n"] = rel;
        entry["s"] = (double)file.size;
        if (file.dir) {
            entry["d"] = true;
        }
        entries.append(entry);
    };

    for (const QString& path : std::as_const(paths)) {
        QFileInfo info(path);
        if (!info.exists() || files.size() >= MAX_OFFER_FILES) {
            continue;
        }

        // Two items with the same name can come from different folders
        QString name = info.fileName();
        if (name.isEmpty()) {
            name = "files";
        }
        for (int n = 2; usedNames.contains(name.toLower()); n++) {
            name = info.completeBaseName() + " (" + QString::number(n) + ")" +
                    (info.suffix().isEmpty() ? "" : "." + info.suffix());
        }
        usedNames.insert(name.toLower());
        top.append(name);

        add(name, info);

        if (info.isDir() && !info.isSymLink()) {
            QDir root(info.absoluteFilePath());
            QDirIterator it(info.absoluteFilePath(),
                            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                            QDirIterator::Subdirectories);
            while (it.hasNext() && files.size() < MAX_OFFER_FILES) {
                it.next();
                QFileInfo child = it.fileInfo();
                if (!child.isDir() && !child.isFile()) {
                    continue;
                }
                add(name + "/" + root.relativeFilePath(child.absoluteFilePath()), child);
            }
        }
    }

    if (files.isEmpty()) {
        return false;
    }

    header["kind"] = "files";
    header["files"] = entries;
    header["top"] = top;
    header["total"] = (double)totalSize;
    return true;
}

void ClipWorker::sendFilesOffer(QStringList paths)
{
    QVector<LocalFile> files;
    QJsonObject header;
    if (!collectFiles(paths, files, header)) {
        return;
    }

    sendOffer(header, QByteArray());
    m_LocalFiles = files;
}

void ClipWorker::sendDrop(QStringList paths)
{
    QVector<LocalFile> files;
    QJsonObject header;
    if (!m_Up || m_Sending || !collectFiles(paths, files, header)) {
        emit dropSent(false);
        return;
    }

    m_DropSeq++;
    m_DropFiles = files;
    header["t"] = "drop";
    header["seq"] = (double)m_DropSeq;
    qInfo() << "Clipboard: pushing" << files.size() << "dropped item(s)";
    sendFrame(header);
}

void ClipWorker::sendCommand(QString command)
{
    if (m_Up && !m_IsServer) {
        QJsonObject header;
        header["t"] = "cmd";
        header["cmd"] = command;
        sendFrame(header);
    }
}

void ClipWorker::sendInfo(QJsonObject info)
{
    if (m_Up && m_IsServer) {
        info["t"] = "info";
        sendFrame(info);
    }
}

void ClipWorker::requestFiles(quint64 seq)
{
    if (!m_Up || seq != m_RemoteSeq || m_RemoteOffer["kind"].toString() != "files" || m_DropReceiving) {
        finishFetch(false);
        return;
    }
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->bytesTotal = (qint64)m_RemoteOffer["total"].toDouble();
    }

    m_ReceiveFile.close();
    m_FetchActive = true;
    m_ReceiveDir = m_ReceiveRoot + "/" + QString::number(seq);
    QDir(m_ReceiveDir).removeRecursively();
    QDir().mkpath(m_ReceiveDir);

    qInfo() << "Clipboard: paste requested, downloading" << m_RemoteOffer["files"].toArray().size() << "item(s)";

    QJsonObject request;
    request["t"] = "get";
    request["seq"] = (double)seq;
    sendFrame(request);
}

void ClipWorker::finishFetch(bool ok)
{
    if (!m_DropReceiving) {
        m_ReceiveFile.close();
    }
    m_FetchActive = false;

    QMutexLocker lock(&m_Fetch->mutex);
    if (m_Fetch->status != ClipFetchState::Running) {
        return;
    }

    if (ok) {
        QStringList paths;
        const QJsonArray top = m_RemoteOffer["top"].toArray();
        for (const QJsonValue& name : top) {
            QString path = receivePath(name.toString());
            if (!path.isEmpty() && QFileInfo::exists(path)) {
                paths << QDir::toNativeSeparators(path);
            }
        }
        m_Fetch->paths = paths;
        m_Fetch->status = paths.isEmpty() ? ClipFetchState::Failed : ClipFetchState::Done;
        qInfo() << "Clipboard: download finished," << m_Fetch->bytesDone << "bytes";
    }
    else {
        m_Fetch->status = ClipFetchState::Failed;
        qWarning() << "Clipboard: download failed";
    }
    m_Fetch->cond.wakeAll();
}

// ---------------------------------------------------------------------------
// Clipboard side
// ---------------------------------------------------------------------------

// Files that are still on the other computer. Nothing is downloaded until
// somebody asks for the data, which is what happens on paste.
class RemoteFilesMime : public QMimeData
{
public:
    RemoteFilesMime(ClipLink* link, quint64 seq)
        : m_Link(link), m_Seq(seq) {}

    QStringList formats() const override
    {
#ifdef Q_OS_WIN32
        // Turned into the native file list by RemoteFilesConverter below
        return QStringList() << MIME_MARK << MIME_REMOTE_FILES;
#else
        return QStringList() << MIME_MARK << "text/uri-list" << "x-special/gnome-copied-files";
#endif
    }

    bool hasFormat(const QString& mimeType) const override
    {
        return formats().contains(mimeType);
    }

protected:
    QVariant retrieveData(const QString& mimeType, QMetaType type) const override
    {
        if (mimeType == MIME_MARK) {
            return QByteArray("1");
        }
        if (!formats().contains(mimeType) || m_Link.isNull()) {
            return QVariant();
        }

        // Text fields of our own window look at every new clipboard to see if
        // there is text to paste, and Qt offers them the file list as text.
        // That is not a paste. Other programs get the data as raw bytes.
        if (type.id() != QMetaType::QByteArray) {
            return QVariant();
        }

        QStringList paths;
        if (!m_Link->fetchFiles(m_Seq, paths)) {
            return QVariant();
        }

        if (mimeType == MIME_REMOTE_FILES) {
            return paths.join('\n').toUtf8();
        }

        QByteArray uris;
        if (mimeType == "x-special/gnome-copied-files") {
            uris = "copy";
            for (const QString& path : std::as_const(paths)) {
                uris += "\n" + QUrl::fromLocalFile(path).toEncoded();
            }
        }
        else {
            for (const QString& path : std::as_const(paths)) {
                uris += QUrl::fromLocalFile(path).toEncoded() + "\r\n";
            }
        }
        return uris;
    }

private:
    QPointer<ClipLink> m_Link;
    quint64 m_Seq;
};

#ifdef Q_OS_WIN32
// Tells Windows that our "files on the other computer" are a regular list of
// files (CF_HDROP). Windows asks for the list when the user pastes; that's
// when the download happens.
class RemoteFilesConverter : public QWindowsMimeConverter
{
public:
    bool canConvertFromMime(const FORMATETC& formatetc, const QMimeData* mimeData) const override
    {
        return formatetc.cfFormat == CF_HDROP && (formatetc.tymed & TYMED_HGLOBAL) &&
                mimeData->hasFormat(MIME_REMOTE_FILES);
    }

    bool convertFromMime(const FORMATETC& formatetc, const QMimeData* mimeData, STGMEDIUM* pmedium) const override
    {
        if (!canConvertFromMime(formatetc, mimeData)) {
            return false;
        }

        // This is the call that blocks while the files are downloaded
        QByteArray data = mimeData->data(MIME_REMOTE_FILES);
        if (data.isEmpty()) {
            return false;
        }

        const QStringList paths = QString::fromUtf8(data).split('\n', Qt::SkipEmptyParts);
        qsizetype chars = 1;
        for (const QString& path : paths) {
            chars += path.size() + 1;
        }

        HGLOBAL global = GlobalAlloc(GHND, sizeof(DROPFILES) + chars * sizeof(wchar_t));
        if (global == nullptr) {
            return false;
        }

        DROPFILES* dropFiles = (DROPFILES*)GlobalLock(global);
        dropFiles->pFiles = sizeof(DROPFILES);
        dropFiles->fWide = TRUE;
        wchar_t* out = (wchar_t*)((char*)dropFiles + sizeof(DROPFILES));
        for (const QString& path : paths) {
            memcpy(out, path.utf16(), path.size() * sizeof(wchar_t));
            out += path.size();
            *out++ = 0;
        }
        *out = 0;
        GlobalUnlock(global);

        pmedium->tymed = TYMED_HGLOBAL;
        pmedium->hGlobal = global;
        pmedium->pUnkForRelease = nullptr;
        return true;
    }

    QList<FORMATETC> formatsForMime(const QString& mimeType, const QMimeData* mimeData) const override
    {
        QList<FORMATETC> formats;
        if (mimeType == MIME_REMOTE_FILES && mimeData->hasFormat(MIME_REMOTE_FILES)) {
            FORMATETC format;
            format.cfFormat = CF_HDROP;
            format.ptd = nullptr;
            format.dwAspect = DVASPECT_CONTENT;
            format.lindex = -1;
            format.tymed = TYMED_HGLOBAL;
            formats.append(format);
        }
        return formats;
    }

    bool canConvertToMime(const QString&, IDataObject*) const override
    {
        return false;
    }

    QVariant convertToMime(const QString&, IDataObject*, QMetaType) const override
    {
        return QVariant();
    }

    QString mimeForFormat(const FORMATETC&) const override
    {
        return QString();
    }
};
#endif

ClipLink::ClipLink(QObject* parent)
    : QObject(parent)
{
#ifdef Q_OS_WIN32
    // Registers itself with Qt, has to live as long as the application
    static RemoteFilesConverter* s_Converter = new RemoteFilesConverter();
    Q_UNUSED(s_Converter);
#endif

    m_Worker = new ClipWorker(&m_Fetch);
    m_Worker->moveToThread(&m_Thread);
    connect(&m_Thread, &QThread::finished, m_Worker, &QObject::deleteLater);
    connect(m_Worker, &ClipWorker::offerReceived, this, &ClipLink::onOfferReceived);
    connect(m_Worker, &ClipWorker::linkChanged, this, &ClipLink::onLinkChanged);
    connect(m_Worker, &ClipWorker::dropReceived, this, &ClipLink::dropReceived);
    connect(m_Worker, &ClipWorker::dropSent, this, &ClipLink::dropSent);
    connect(m_Worker, &ClipWorker::commandReceived, this, &ClipLink::onCommandReceived);
    connect(m_Worker, &ClipWorker::forgetRequested, this, &ClipLink::forgetRequested);
    connect(m_Worker, &ClipWorker::guestMessage, this, &ClipLink::guestMessage);
    connect(m_Worker, &ClipWorker::guestClosed, this, &ClipLink::guestClosed);
    connect(m_Worker, &ClipWorker::linkPeer, this, &ClipLink::linkPeer);
    connect(m_Worker, &ClipWorker::linkChanged, this, &ClipLink::linkChanged);
    m_Thread.setObjectName("BoxoLight clipboard");
    m_Thread.start();

    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &ClipLink::onClipboardChanged);

    // Test hook: drive the clipboard through files in a directory. Lets the
    // channel be checked on machines without a display.
    m_TestDir = qEnvironmentVariable("BOXOLIGHT_CLIP_TEST");
    if (!m_TestDir.isEmpty()) {
        m_TestTimer = new QTimer(this);
        connect(m_TestTimer, &QTimer::timeout, this, &ClipLink::runTestCommand);
        m_TestTimer->start(150);
    }
}

ClipLink::~ClipLink()
{
    {
        // Nobody should be waiting for us anymore
        QMutexLocker lock(&m_Fetch.mutex);
        if (m_Fetch.status == ClipFetchState::Running) {
            m_Fetch.status = ClipFetchState::Failed;
        }
        m_Fetch.cond.wakeAll();
    }

    QMetaObject::invokeMethod(m_Worker, "stop", Qt::BlockingQueuedConnection);
    m_Thread.quit();
    m_Thread.wait();
}

void ClipLink::startServer(int port, QString certPath, QString keyPath, QString statePath)
{
    m_IsServer = true;
    QMetaObject::invokeMethod(m_Worker, "startServer", Qt::QueuedConnection,
                              Q_ARG(int, port), Q_ARG(QString, certPath),
                              Q_ARG(QString, keyPath), Q_ARG(QString, statePath));
}

void ClipLink::startClient(QString host, int port, QByteArray certPem, QByteArray keyPem, QByteArray serverCertPem)
{
    QMetaObject::invokeMethod(m_Worker, "startClient", Qt::QueuedConnection,
                              Q_ARG(QString, host), Q_ARG(int, port), Q_ARG(QByteArray, certPem),
                              Q_ARG(QByteArray, keyPem), Q_ARG(QByteArray, serverCertPem));
}

void ClipLink::guestSend(quint64 id, QJsonObject message, bool close)
{
    QMetaObject::invokeMethod(m_Worker, "guestSend", Qt::QueuedConnection,
                              Q_ARG(quint64, id), Q_ARG(QJsonObject, message), Q_ARG(bool, close));
}

void ClipLink::dropPeer()
{
    QMetaObject::invokeMethod(m_Worker, "dropPeer", Qt::QueuedConnection);
}

void ClipLink::setShareClipboard(bool share)
{
    m_ShareClipboard = share;
}

void ClipLink::finishForget(quint64 id)
{
    QMetaObject::invokeMethod(m_Worker, "finishForget", Qt::QueuedConnection, Q_ARG(quint64, id));
}

// Before pairing with a host anew: its agent may still hold what is left of
// the previous pairing of this device (Sunshine refuses a device it has twice)
// or a request that was never answered. It is asked to drop both. Hosts
// without our agent don't answer, and then pairing goes on as it always did.
void ClipLink::forgetDevice(QString host, int port, QByteArray certPem, QByteArray keyPem,
                            QObject* context, std::function<void()> done)
{
    QSslSocket* socket = new QSslSocket(context);
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(QSslCertificate(certPem));
    config.setPrivateKey(QSslKey(keyPem, QSsl::Rsa));
    // We aren't paired, so there is no certificate to expect. Nothing but
    // the request itself is said here.
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    socket->setSslConfiguration(config);

    auto finished = std::make_shared<bool>(false);
    auto finish = [socket, finished, done]() {
        if (*finished) {
            return;
        }
        *finished = true;
        socket->disconnect();
        socket->abort();
        socket->deleteLater();
        done();
    };

    QObject::connect(socket, &QSslSocket::encrypted, socket, [socket]() {
        QByteArray header = "{\"t\":\"forget\"}";
        char sizes[8];
        qToBigEndian<quint32>((quint32)header.size(), sizes);
        qToBigEndian<quint32>(0, sizes + 4);
        socket->write(sizes, sizeof(sizes));
        socket->write(header);
    });
    QObject::connect(socket, &QSslSocket::readyRead, socket, finish);
    QObject::connect(socket, &QSslSocket::disconnected, socket, finish);
    QObject::connect(socket, &QSslSocket::errorOccurred, socket, [finish](QAbstractSocket::SocketError) { finish(); });
    QObject::connect(socket, &QSslSocket::sslErrors, socket, [socket](const QList<QSslError>&) { socket->ignoreSslErrors(); });

    // Nobody listening behind a firewall looks like silence
    QTimer::singleShot(1500, socket, [socket, finish]() {
        if (!socket->isEncrypted()) {
            finish();
        }
    });
    QTimer::singleShot(5000, socket, finish);

    socket->connectToHostEncrypted(host, port);
}

void ClipLink::onLinkChanged(bool up)
{
    m_Up = up;
    {
        // Another device counts its offers from the start again
        QMutexLocker lock(&m_Fetch.mutex);
        if (m_Fetch.status != ClipFetchState::Running) {
            m_Fetch.seq = 0;
            m_Fetch.status = ClipFetchState::Idle;
            m_Fetch.paths.clear();
        }
    }
    if (up) {
        // The other side has just learned what we had; forget what it had
        m_LastText.clear();
        m_LastImage = QImage();

        if (m_IsServer) {
            QJsonObject info = m_HostInfo;
            info["screens"] = (int)QGuiApplication::screens().size();
            QMetaObject::invokeMethod(m_Worker, "sendInfo", Qt::QueuedConnection, Q_ARG(QJsonObject, info));
        }
    }
    else {
        QMutexLocker lock(&m_Fetch.mutex);
        m_Fetch.peerScreens = 0;
        m_Fetch.peerScreen = QSize();
        m_Fetch.peerPrivacy = -1;
        m_Fetch.sendActive = false;
        m_Fetch.dropActive = false;
    }
}

void ClipLink::sendDrop(QStringList paths)
{
    QMetaObject::invokeMethod(m_Worker, "sendDrop", Qt::QueuedConnection, Q_ARG(QStringList, paths));
}

void ClipLink::sendCommand(QString command)
{
    QMetaObject::invokeMethod(m_Worker, "sendCommand", Qt::QueuedConnection, Q_ARG(QString, command));
}

int ClipLink::peerScreens()
{
    QMutexLocker lock(&m_Fetch.mutex);
    return m_Fetch.peerScreens;
}

QSize ClipLink::peerScreen()
{
    QMutexLocker lock(&m_Fetch.mutex);
    return m_Fetch.peerScreen.width() > 0 && m_Fetch.peerScreen.height() > 0 ? m_Fetch.peerScreen : QSize();
}

int ClipLink::peerPrivacy()
{
    QMutexLocker lock(&m_Fetch.mutex);
    return m_Fetch.peerPrivacy;
}

void ClipLink::setHostInfo(QJsonObject info)
{
    if (info == m_HostInfo) {
        return;
    }
    m_HostInfo = info;
    if (m_Up && m_IsServer && m_Worker != nullptr) {
        info["screens"] = (int)QGuiApplication::screens().size();
        QMetaObject::invokeMethod(m_Worker, "sendInfo", Qt::QueuedConnection, Q_ARG(QJsonObject, info));
    }
}

bool ClipLink::transfer(QString& text, double& fraction)
{
    QMutexLocker lock(&m_Fetch.mutex);
    if (m_Fetch.status == ClipFetchState::Running || m_Fetch.dropActive) {
        text = Tr("Receiving files");
        fraction = m_Fetch.bytesTotal > 0 ? qMin(1.0, (double)m_Fetch.bytesDone / m_Fetch.bytesTotal) : -1;
        return true;
    }
    if (m_Fetch.sendActive) {
        text = Tr("Sending files");
        fraction = m_Fetch.sendTotal > 0 ? qMin(1.0, (double)m_Fetch.sendDone / m_Fetch.sendTotal) : -1;
        return true;
    }
    return false;
}

void ClipLink::onCommandReceived(QString command)
{
    if (!m_IsServer) {
        return;
    }

    qInfo() << "Clipboard: command" << command;
    emit hostCommand(command);
    if (command == "lock") {
#ifdef Q_OS_WIN32
        LockWorkStation();
#else
        if (!QProcess::startDetached("loginctl", QStringList() << "lock-session")) {
            QProcess::startDetached("xdg-screensaver", QStringList() << "lock");
        }
#endif
    }
}

void ClipLink::pump()
{
#ifndef Q_OS_WIN32
    // On Windows the stream's own message loop keeps Qt's clipboard alive.
    // Elsewhere somebody has to run Qt's events.
    // (Also while not connected: the news that we are comes as an event.)
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
#endif
}

void ClipLink::onClipboardChanged()
{
    if (!m_ShareClipboard) {
        return;
    }

    const QMimeData* mimeData = QGuiApplication::clipboard()->mimeData();
    if (mimeData == nullptr || mimeData->hasFormat(MIME_MARK)) {
        // Empty or put there by us
        return;
    }

    if (mimeData->hasUrls()) {
        QStringList paths;
        const auto urls = mimeData->urls();
        for (const QUrl& url : urls) {
            if (url.isLocalFile()) {
                paths << url.toLocalFile();
            }
        }
        if (!paths.isEmpty()) {
            QMetaObject::invokeMethod(m_Worker, "sendFilesOffer", Qt::QueuedConnection,
                                      Q_ARG(QStringList, paths));
            return;
        }
    }

    if (mimeData->hasText()) {
        QString text = mimeData->text();
        if (text.isEmpty() || text.size() > MAX_TEXT_SIZE || text == m_LastText) {
            return;
        }
        m_LastText = text;

        QJsonObject header;
        header["kind"] = "text";
        QMetaObject::invokeMethod(m_Worker, "sendOffer", Qt::QueuedConnection,
                                  Q_ARG(QJsonObject, header), Q_ARG(QByteArray, text.toUtf8()));
        return;
    }

    if (mimeData->hasImage()) {
        QImage image = qvariant_cast<QImage>(mimeData->imageData());
        if (image.isNull() || (qint64)image.width() * image.height() > MAX_IMAGE_PIXELS || image == m_LastImage) {
            return;
        }
        m_LastImage = image;

        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        if (!image.save(&buffer, "PNG") || png.size() > MAX_PAYLOAD_SIZE) {
            return;
        }

        QJsonObject header;
        header["kind"] = "image";
        QMetaObject::invokeMethod(m_Worker, "sendOffer", Qt::QueuedConnection,
                                  Q_ARG(QJsonObject, header), Q_ARG(QByteArray, png));
    }
}

void ClipLink::onOfferReceived(QJsonObject header, QByteArray payload)
{
    if (!m_ShareClipboard) {
        return;
    }

    QString kind = header["kind"].toString();
    QMimeData* mimeData;

    if (kind == "text") {
        QString text = QString::fromUtf8(payload);
        m_LastText = text;
        mimeData = new QMimeData();
        mimeData->setText(text);
        mimeData->setData(MIME_MARK, "1");
    }
    else if (kind == "image") {
        QImage image;
        if (!image.loadFromData(payload, "PNG")) {
            return;
        }
        m_LastImage = image;
        mimeData = new QMimeData();
        mimeData->setImageData(image);
        mimeData->setData(MIME_MARK, "1");
    }
    else if (kind == "files") {
        mimeData = new RemoteFilesMime(this, (quint64)header["seq"].toDouble());
    }
    else {
        return;
    }

    QGuiApplication::clipboard()->setMimeData(mimeData);
}

bool ClipLink::fetchFiles(quint64 seq, QStringList& paths)
{
    QMutexLocker lock(&m_Fetch.mutex);

    // The same paste asks more than once (and so does the next paste)
    if (m_Fetch.seq == seq && m_Fetch.status == ClipFetchState::Done) {
        paths = m_Fetch.paths;
        return true;
    }

    if (!(m_Fetch.seq == seq && m_Fetch.status == ClipFetchState::Running)) {
        m_Fetch.seq = seq;
        m_Fetch.status = ClipFetchState::Running;
        m_Fetch.paths.clear();
        m_Fetch.bytesDone = 0;
        QMetaObject::invokeMethod(m_Worker, "requestFiles", Qt::QueuedConnection, Q_ARG(quint64, seq));
    }

    while (m_Fetch.status == ClipFetchState::Running) {
        m_Fetch.cond.wait(&m_Fetch.mutex, 250);

        // Lets the stream show how far the download is
        if (tick) {
            m_Fetch.mutex.unlock();
            tick();
            m_Fetch.mutex.lock();
        }

#ifdef Q_OS_WIN32
        // We're inside a paste and can't run our message loop, but a look at
        // the queue keeps Windows from declaring the stream window hung.
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_NOYIELD);
#endif
    }

    if (m_Fetch.seq == seq && m_Fetch.status == ClipFetchState::Done) {
        paths = m_Fetch.paths;
        return true;
    }
    return false;
}

void ClipLink::runTestCommand()
{
    QFile commandFile(m_TestDir + "/cmd");
    if (!commandFile.open(QIODevice::ReadOnly)) {
        return;
    }
    QString command = QString::fromUtf8(commandFile.readAll()).trimmed();
    commandFile.close();
    commandFile.remove();

    QClipboard* clipboard = QGuiApplication::clipboard();
    QString verb = command.section(' ', 0, 0);
    QString argument = command.section(' ', 1);
    QString result = "ok";

    if (verb == "text") {
        clipboard->setText(argument);
    }
    else if (verb == "files") {
        QList<QUrl> urls;
        const QStringList paths = argument.split('|', Qt::SkipEmptyParts);
        for (const QString& path : paths) {
            urls << QUrl::fromLocalFile(path);
        }
        QMimeData* mimeData = new QMimeData();
        mimeData->setUrls(urls);
        clipboard->setMimeData(mimeData);
    }
    else if (verb == "drop") {
        sendDrop(argument.split('|', Qt::SkipEmptyParts));
    }
    else if (verb == "info") {
        QString text;
        double fraction = 0;
        bool active = transfer(text, fraction);
        result = QString("screens=%1 transfer=%2 %3").arg(peerScreens()).arg(active).arg(fraction);
    }
    else if (verb == "dump") {
        const QMimeData* mimeData = clipboard->mimeData();
        if (mimeData == nullptr) {
            result = "empty";
        }
        else if (mimeData->hasFormat(MIME_REMOTE_FILES)) {
            result = "files:" + QString::fromUtf8(mimeData->data(MIME_REMOTE_FILES)).replace('\n', '|');
        }
        else if (mimeData->hasFormat(MIME_MARK) && mimeData->hasFormat("text/uri-list")) {
            // The way another program gets it
            QStringList paths;
            const auto lines = mimeData->data("text/uri-list").split('\n');
            for (const QByteArray& line : lines) {
                if (!line.trimmed().isEmpty()) {
                    paths << QUrl::fromEncoded(line.trimmed()).toLocalFile();
                }
            }
            result = "files:" + paths.join('|');
        }
        else if (mimeData->hasUrls()) {
            QStringList paths;
            const auto urls = mimeData->urls();
            for (const QUrl& url : urls) {
                paths << url.toLocalFile();
            }
            result = "files:" + paths.join('|');
        }
        else if (mimeData->hasText()) {
            result = "text:" + mimeData->text();
        }
        else if (mimeData->hasImage()) {
            QImage image = qvariant_cast<QImage>(mimeData->imageData());
            result = QString("image:%1x%2").arg(image.width()).arg(image.height());
        }
        else {
            result = "formats:" + mimeData->formats().join(',');
        }
        result += "\nformats:" + mimeData->formats().join(',');
        result += m_Up ? "\nlink:up" : "\nlink:down";
    }

    QFile out(m_TestDir + "/out.tmp");
    if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        out.write(result.toUtf8());
        out.close();
        QFile::remove(m_TestDir + "/out");
        out.rename(m_TestDir + "/out");
    }
}
