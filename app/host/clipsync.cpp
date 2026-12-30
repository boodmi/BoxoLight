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
#include <QThreadPool>
#include <QUrl>
#include <QScreen>
#include <QProcess>
#include <QtEndian>

#ifdef Q_OS_WIN32
#include <windows.h>
#endif

// Marks clipboard contents that we put there ourselves, so they aren't sent back
#define MIME_MARK "application/x-boxolight-remote"

#define MAX_HEADER_SIZE (32 * 1024 * 1024)
#define MAX_PAYLOAD_SIZE (96 * 1024 * 1024)
#define MAX_TEXT_SIZE (4 * 1024 * 1024)
#define MAX_IMAGE_PIXELS (40 * 1000 * 1000)
#define MAX_OFFER_FILES 50000
#define CHUNK_SIZE (256 * 1024)
#define SMALL_CHUNK_SIZE (32 * 1024)
#define SEND_WINDOW (1024 * 1024)
// Limits of the data on the way, and how much longer than on an idle line it
// may take (see ClipWorker::onAck)
#define MIN_WINDOW (64 * 1024)
#define FIRST_WINDOW (256 * 1024)
#define MAX_WINDOW (16 * 1024 * 1024)
#define EXTRA_DELAY_MS 60
#define ACK_STEP (32 * 1024)
// A download that nobody reads is stopped after this time, one that gets
// nothing from the other side is given up
#define FETCH_IDLE_MS 10000
#define FETCH_STALL_MS 30000

// ---------------------------------------------------------------------------
// Network side
// ---------------------------------------------------------------------------

ClipWorker::ClipWorker(ClipFetchState* fetchState, RemoteFilesPtr files)
    : m_Fetch(fetchState), m_Files(files)
{
    // The user's own folder, not the common one for temporary files: others
    // have no business here, and files may be bigger than the memory
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/clip";
    QDir().mkpath(base);
    QFile::setPermissions(base, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    m_ReceiveRoot = base + "/" + QString::number(QCoreApplication::applicationPid()) + "-" +
            QString::number(QRandomGenerator::global()->generate(), 16);

    // Files pasted during earlier sessions are of no use anymore
    QThreadPool::globalInstance()->start([base]() {
        QDateTime limit = QDateTime::currentDateTime().addDays(-1);
        const auto oldDirs = QDir(base).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QFileInfo& info : oldDirs) {
            if (info.lastModified() < limit) {
                QDir(info.absoluteFilePath()).removeRecursively();
            }
        }
    });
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
    bool found = false;
    for (int i = 0; i < m_Knocks.size() && !found; i++) {
        if (m_Knocks[i].socket == socket) {
            m_Knocks.removeAt(i);
            found = true;
        }
    }
    if (!found) {
        // Became something else meanwhile, and belongs to somebody else
        return;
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

    // Who asked to be forgotten gets nothing but the answer to that
    if (m_Knocks[index].asked) {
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
    m_NextGet = QJsonObject();
    m_Buffer.clear();

    if (m_Socket != nullptr) {
        QSslSocket* socket = m_Socket;
        m_Socket = nullptr;
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }

    // Whoever waits for files should not wait forever
    for (const auto& weak : std::as_const(m_Offers)) {
        if (RemoteOfferPtr offer = weak.lock()) {
            m_Files->setGone(offer);
        }
    }
    m_Offers.clear();
    m_FetchQueue.clear();
    if (m_FetchOffer) {
        endFetch(false);
    }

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

// Turns a path from the other computer into a safe one: a full path for
// dropped files, a relative one for copied files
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
    return clean.join('/');
}

void ClipWorker::handleFrame(const QJsonObject& header, const QByteArray& payload)
{
    QString type = header["t"].toString();

    if (type == "c") {
        // A piece of the file being received
        m_FetchHeard = RemoteFiles::now();
        m_RunBytes += payload.size();
        if (m_ReceiveFile.isOpen()) {
            qint64 take = qMin<qint64>(payload.size(), m_ReceiveLeft);
            m_ReceiveLeft -= take;
            if (take > 0 && m_ReceiveFile.write(payload.constData(), take) != take) {
                qWarning() << "Clipboard: can't write" << m_ReceiveFile.fileName() << m_ReceiveFile.errorString();
                if (m_DropReceiving) {
                    refuseDrop();
                }
                else {
                    stopFetch(false);
                }
                return;
            }
            {
                QMutexLocker lock(&m_Fetch->mutex);
                m_Fetch->bytesDone += take;
            }
            if (!m_DropReceiving) {
                m_Files->received(m_FetchOffer, m_ReceiveIndex, take);
            }
        }
        acknowledge(false);
    }
    else if (type == "ack") {
        onAck(header);
    }
    else if (type == "clip") {
        QString kind = header["kind"].toString();
        qInfo() << "Clipboard: remote" << kind << "offered";

        // A download that goes on isn't touched: it may be for a paste that
        // was made before this
        QImage image;
        RemoteOfferPtr offer;
        QStringList paths;
        if (kind == "image") {
            if (!image.loadFromData(payload, "PNG")) {
                return;
            }
        }
        else if (kind == "files") {
            offer = makeOffer(header);
            if (!offer) {
                return;
            }
#ifdef Q_OS_LINUX
            if (!m_Fuse) {
                m_Fuse.reset(new FuseFiles(m_Files));
            }
            if (m_Fuse->mount()) {
                paths = m_Fuse->publish(offer);
            }
#endif
            m_Offers.removeIf([](const std::weak_ptr<RemoteOffer>& weak) { return weak.expired(); });
            m_Offers << offer;
        }
        emit offerReceived(kind, kind == "text" ? payload : QByteArray(), image, offer, paths);
    }
    else if (type == "get") {
        quint64 seq = (quint64)header["seq"].toDouble();
        bool counts = header["run"].toInt() > 0;
        bool resumes = m_Sending && !m_SendIsDrop && counts && seq == m_SendSeq;

        if (!resumes && (seq != m_LocalSeq || m_LocalFiles.isEmpty() || (m_Sending && !counts))) {
            QJsonObject reply;
            reply["t"] = "err";
            reply["seq"] = (double)seq;
            if (counts) {
                reply["run"] = header["run"];
            }
            sendFrame(reply);
            return;
        }
        if (m_Sending && m_SendIsDrop) {
            // One thing at a time
            m_NextGet = header;
            return;
        }

        // Asking again means that the previous request doesn't count anymore
        QVector<LocalFile> files = resumes ? m_SendFiles : m_LocalFiles;
        if (m_Sending) {
            endSending(false);
        }
        qInfo() << "Clipboard: sending" << files.size() << "item(s)" << "from" << header["from"].toInt();
        m_SendFiles = files;
        startSending(false, header);
    }
    else if (type == "stop") {
        if (m_Sending && !m_SendIsDrop && header["run"].toInt() == m_SendRun) {
            qInfo() << "Clipboard: the other side doesn't need the rest";
            endSending(false);
        }
    }
    else if (type == "drop") {
        // The other side pushes files to us. Only the computer being
        // controlled takes them.
        quint64 seq = (quint64)header["seq"].toDouble();
        if (!m_IsServer || m_DropReceiving || m_FetchOffer) {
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
        m_ReceiveRun = ++m_RunCounter;
        m_RunSeen = false;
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
        request["run"] = m_ReceiveRun;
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
        m_SendFiles = m_DropFiles;
        startSending(true, header);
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
    else if (type == "fstart" || type == "fbad") {
        bool drop = header["drop"].toBool();
        if (drop != m_DropReceiving || (!drop && !m_FetchOffer) ||
                (quint64)header["seq"].toDouble() != (drop ? m_DropRemoteSeq : m_FetchOffer->seq) ||
                (header.contains("run") && header["run"].toInt() != m_ReceiveRun)) {
            // Files arrive only when we have asked for them
            return;
        }
        closeReceived();
        if (!m_RunSeen) {
            m_RunSeen = true;
            m_PeerCounts = header.contains("run");
            m_RunBytes = 0;
            m_RunAcked = 0;
        }
        m_FetchHeard = RemoteFiles::now();

        int id = header["id"].toInt(-1);
        if (!drop) {
            if (id < 0 || id >= m_FetchOffer->items.size()) {
                return;
            }
            // Only this thread changes the states
            if (type == "fbad") {
                qWarning() << "Clipboard: the other side can't read" << m_FetchOffer->items[id].name;
                m_Files->setState(m_FetchOffer, id, RemoteOffer::Failed);
                return;
            }
            if (m_FetchOffer->items[id].state == RemoteOffer::Ready) {
                return;
            }
            m_Files->restart(m_FetchOffer, id);
            m_ReceiveIndex = id;
            m_ReceiveLeft = m_FetchOffer->items[id].size;
            QString path = m_FetchOffer->path(id);
            if (m_FetchOffer->keep) {
                QDir().mkpath(QFileInfo(path).absolutePath());
            }
            m_ReceiveFile.setFileName(path);
            // Unbuffered: it is read while we write it
            if (!m_ReceiveFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Unbuffered)) {
                qWarning() << "Clipboard: can't create" << path << m_ReceiveFile.errorString();
                stopFetch(false);
            }
            return;
        }

        QJsonObject entry = m_DropOffer["files"].toArray().at(id).toObject();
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
                refuseDrop();
            }
        }
    }
    else if (type == "done") {
        if (header.contains("run") && header["run"].toInt() != m_ReceiveRun) {
            return;
        }
        if (header["drop"].toBool()) {
            if (m_DropReceiving && (quint64)header["seq"].toDouble() == m_DropRemoteSeq) {
                acknowledge(true);
                endDropReceive(true);
            }
        }
        else if (m_FetchOffer && (quint64)header["seq"].toDouble() == m_FetchOffer->seq) {
            // What hasn't come by now isn't coming
            closeReceived();
            for (int i = 0; i < m_FetchOffer->items.size(); i++) {
                if (m_FetchOffer->items[i].state == RemoteOffer::Missing) {
                    m_Files->setState(m_FetchOffer, i, RemoteOffer::Failed);
                }
            }
            endFetch(true);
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
        else if (m_FetchOffer && (quint64)header["seq"].toDouble() == m_FetchOffer->seq &&
                 (!header.contains("run") || header["run"].toInt() == m_ReceiveRun)) {
            endFetch(false);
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

void ClipWorker::startSending(bool drop, const QJsonObject& request)
{
    m_Sending = true;
    m_SendIsDrop = drop;
    m_SendSeq = (quint64)request["seq"].toDouble();
    m_SendIndex = qMax(0, qMin(request["from"].toInt(), (int)m_SendFiles.size()));
    m_SendFile.close();

    m_SendRun = request["run"].toInt();
    m_SentBytes = 0;
    m_AckedBytes = 0;
    m_Window = FIRST_WINDOW;
    m_SlowStart = true;
    m_LastBytes = false;
    m_BaseDelay = m_NextBaseDelay = -1;
    m_BaseDelayTime = RemoteFiles::now();
    m_SentMarks.clear();

    qint64 total = 0, before = 0;
    for (int i = 0; i < m_SendFiles.size(); i++) {
        total += m_SendFiles[i].size;
        before += i < m_SendIndex ? m_SendFiles[i].size : 0;
    }
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendActive = true;
        m_Fetch->sendDone = before;
        m_Fetch->sendTotal = total;
    }
    pumpSend();
}

// The pace of sending. All that is sent and not acknowledged yet is either
// flying or standing in a queue; the more of it, the longer the queue. So the
// amount grows while an acknowledgement takes about as long as on an idle
// line and shrinks when it takes noticeably longer.
void ClipWorker::onAck(const QJsonObject& header)
{
    if (!m_Sending || m_SendRun == 0 || header["run"].toInt() != m_SendRun) {
        return;
    }
    qint64 bytes = qMax(m_AckedBytes, qMin((qint64)header["n"].toDouble(), m_SentBytes));
    qint64 fresh = bytes - m_AckedBytes;
    m_AckedBytes = bytes;
    if (m_LastBytes && m_AckedBytes == m_SentBytes) {
        endSending(true);
        return;
    }

    qint64 now = RemoteFiles::now();
    qint64 delay = -1;
    while (!m_SentMarks.isEmpty() && m_SentMarks.head().bytes <= bytes) {
        delay = now - m_SentMarks.dequeue().time;
    }
    if (delay >= 0 && fresh > 0) {
        // The shortest time of the last half a minute or so stands for the
        // idle line (the way through the network may change)
        m_BaseDelay = m_BaseDelay < 0 ? delay : qMin(m_BaseDelay, delay);
        m_NextBaseDelay = m_NextBaseDelay < 0 ? delay : qMin(m_NextBaseDelay, delay);
        if (now - m_BaseDelayTime > 30000) {
            m_BaseDelayTime = now;
            m_BaseDelay = m_NextBaseDelay;
            m_NextBaseDelay = -1;
        }

        double room = 1.0 - (double)(delay - m_BaseDelay) / EXTRA_DELAY_MS;
        if (m_SlowStart && room > 0) {
            m_Window += fresh;
        }
        else {
            if (m_SlowStart) {
                m_SlowStart = false;
                m_Window /= 2;
            }
            else if (room > 0) {
                m_Window += (qint64)(room * fresh * SMALL_CHUNK_SIZE * 2 / m_Window);
            }
            else {
                m_Window -= (qint64)(qMin(1.0, -room) * fresh / 2);
            }
        }
        m_Window = qMax<qint64>(MIN_WINDOW, qMin<qint64>(m_Window, MAX_WINDOW));
    }
    pumpSend();
}

bool ClipWorker::canSend() const
{
    if (!m_Sending || m_LastBytes || m_Socket == nullptr ||
            m_Socket->bytesToWrite() + m_Socket->encryptedBytesToWrite() >= SEND_WINDOW) {
        return false;
    }
    return m_SendRun == 0 || m_SentBytes - m_AckedBytes < m_Window;
}

// Tells the sender how much has arrived
void ClipWorker::acknowledge(bool all)
{
    if (!m_PeerCounts || !m_RunSeen || m_RunBytes - m_RunAcked < (all ? 1 : ACK_STEP)) {
        return;
    }
    m_RunAcked = m_RunBytes;
    QJsonObject ack;
    ack["t"] = "ack";
    ack["run"] = m_ReceiveRun;
    ack["n"] = (double)m_RunBytes;
    sendFrame(ack);
}

void ClipWorker::endSending(bool ok)
{
    bool drop = m_SendIsDrop;
    m_Sending = false;
    m_SendFile.close();
    m_SendFiles.clear();
    m_SentMarks.clear();
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendActive = false;
    }
    if (drop) {
        m_DropFiles.clear();
        emit dropSent(ok);
    }
    if (!m_NextGet.isEmpty() && m_Up) {
        QJsonObject request = m_NextGet;
        m_NextGet = QJsonObject();
        QMetaObject::invokeMethod(this, [this, request]() {
            if (m_Up) {
                handleFrame(request, QByteArray());
            }
        }, Qt::QueuedConnection);
    }
}

// Dropped files can't be stored here
void ClipWorker::refuseDrop()
{
    QJsonObject reply;
    reply["t"] = "err";
    reply["seq"] = (double)m_DropRemoteSeq;
    reply["drop"] = true;
    sendFrame(reply);
    endDropReceive(false);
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
    nextFetch();
}

void ClipWorker::pumpSend()
{
    while (canSend()) {
        // What every frame about this transfer says
        auto frame = [this](const char* type) {
            QJsonObject header;
            header["t"] = type;
            header["seq"] = (double)m_SendSeq;
            if (m_SendRun != 0) {
                header["run"] = m_SendRun;
            }
            if (m_SendIsDrop) {
                header["drop"] = true;
            }
            return header;
        };
        // Older versions can't do without a file, and a drop is all or nothing
        auto unreadable = [this, frame]() {
            qWarning() << "Clipboard: can't read" << m_SendFile.fileName() << m_SendFile.errorString();
            m_SendFile.close();
            if (m_SendRun == 0 || m_SendIsDrop) {
                sendFrame(frame("err"));
                endSending(false);
                return;
            }
            QJsonObject bad = frame("fbad");
            bad["id"] = m_SendIndex;
            sendFrame(bad);
            m_SendIndex++;
        };

        if (!m_SendFile.isOpen()) {
            if (m_SendIndex >= m_SendFiles.size()) {
                sendFrame(frame("done"));
                qInfo() << "Clipboard: sent everything";
                if (m_SendIsDrop && m_SendRun != 0 && m_AckedBytes < m_SentBytes) {
                    // "Sent" is said when the files are there
                    m_LastBytes = true;
                    return;
                }
                endSending(true);
                return;
            }

            const LocalFile& file = m_SendFiles[m_SendIndex];
            QJsonObject start = frame("fstart");
            start["id"] = m_SendIndex;

            if (file.dir) {
                sendFrame(start);
                m_SendIndex++;
                continue;
            }

            m_SendFile.setFileName(file.path);
            if (!m_SendFile.open(QIODevice::ReadOnly)) {
                unreadable();
                continue;
            }
            m_SendLeft = file.size;
            sendFrame(start);
        }

        if (m_SendLeft <= 0) {
            m_SendFile.close();
            m_SendIndex++;
            continue;
        }

        // Exactly as much as was announced, even if the file has changed
        qint64 size = m_SendRun != 0 && m_Window < 1024 * 1024 ? SMALL_CHUNK_SIZE : CHUNK_SIZE;
        QByteArray chunk = m_SendFile.read(qMin(size, m_SendLeft));
        if (chunk.isEmpty()) {
            unreadable();
            continue;
        }
        m_SendLeft -= chunk.size();

        QJsonObject piece;
        piece["t"] = "c";
        sendFrame(piece, chunk);
        m_SentBytes += chunk.size();
        if (m_SendRun != 0) {
            m_SentMarks.enqueue({ m_SentBytes, RemoteFiles::now() });
        }

        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->sendDone += chunk.size();
    }
}

void ClipWorker::sendImage(QImage image)
{
    // The fast level: the picture goes over the network once
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG", 80) || png.size() > MAX_PAYLOAD_SIZE) {
        return;
    }
    QJsonObject header;
    header["kind"] = "image";
    sendOffer(header, png);
}

void ClipWorker::sendOffer(QJsonObject header, QByteArray payload)
{
    if (m_Sending && !m_SendIsDrop && m_SendRun == 0) {
        // The files being pasted on the other side are not on our clipboard
        // anymore, and versions before 1.8 stop the paste because of that
        QJsonObject reply;
        reply["t"] = "err";
        reply["seq"] = (double)m_SendSeq;
        sendFrame(reply);
        endSending(false);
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
        file.path = info.absoluteFilePath();
        file.dir = info.isDir();
        file.size = file.dir ? 0 : info.size();
        files.append(file);
        totalSize += file.size;

        QJsonObject entry;
        entry["n"] = rel;
        entry["s"] = (double)file.size;
        entry["m"] = (double)info.lastModified().toSecsSinceEpoch();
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

// Turns the list from the other computer into something that can be shown here
RemoteOfferPtr ClipWorker::makeOffer(const QJsonObject& header)
{
    static quint64 s_Key = 0;

    auto offer = std::make_shared<RemoteOffer>();
    offer->key = ++s_Key;
    offer->seq = (quint64)header["seq"].toDouble();
    offer->dir = m_ReceiveRoot + "/" + QString::number(offer->key);

    // Cleaning may make two names equal, and some systems don't tell "A" from "a"
    QSet<QString> used;
    const QJsonArray files = header["files"].toArray();
    offer->items.reserve(files.size());
    for (const QJsonValue& value : files) {
        QJsonObject entry = value.toObject();
        QStringList parts;
        const QStringList rawParts = entry["n"].toString().split('/', Qt::SkipEmptyParts);
        for (const QString& part : rawParts) {
            parts << cleanPart(part);
        }

        RemoteOffer::Item item;
        item.name = parts.isEmpty() ? QString("_") : parts.join('/');
        item.dir = entry["d"].toBool();
        item.size = item.dir ? 0 : qMax<qint64>(0, (qint64)entry["s"].toDouble());
        item.modified = (qint64)entry["m"].toDouble();
        if (!item.dir) {
            QString name = item.name;
            for (int n = 2; used.contains(item.name.toLower()); n++) {
                item.name = name + " (" + QString::number(n) + ")";
            }
        }
        used.insert(item.name.toLower());
        if (!item.name.contains('/') && !offer->top.contains(item.name)) {
            offer->top << item.name;
        }
        // Nothing to download
        item.state = item.size == 0 ? RemoteOffer::Ready : RemoteOffer::Missing;
        offer->total += item.size;
        offer->items << item;
    }

    return offer->items.isEmpty() ? nullptr : offer;
}

void ClipWorker::requestFiles(RemoteOfferPtr offer)
{
    if (offer == m_FetchOffer || m_FetchQueue.contains(offer)) {
        return;
    }
    if (!m_Up || offer->gone) {
        m_Files->fetchEnded(offer, false);
        return;
    }
    m_FetchQueue.enqueue(offer);
    nextFetch();
}

void ClipWorker::nextFetch()
{
    while (m_Up && !m_FetchOffer && !m_DropReceiving && !m_FetchQueue.isEmpty()) {
        beginFetch(m_FetchQueue.dequeue());
    }
}

void ClipWorker::beginFetch(const RemoteOfferPtr& offer)
{
    if (!QDir().mkpath(offer->dir)) {
        qWarning() << "Clipboard: can't create" << offer->dir;
        m_Files->fetchEnded(offer, false);
        return;
    }
    if (offer->keep) {
        // Real files for whoever pastes, so the empty ones count too
        for (int i = 0; i < offer->items.size(); i++) {
            if (offer->items[i].dir) {
                QDir().mkpath(offer->path(i));
            }
            else if (offer->items[i].size == 0) {
                QDir().mkpath(QFileInfo(offer->path(i)).absolutePath());
                QFile empty(offer->path(i));
                (void)empty.open(QIODevice::WriteOnly);
            }
        }
    }

    // A download that was stopped goes on with the first file that isn't here
    int from = 0;
    qint64 done = 0;
    while (from < offer->items.size() && offer->items[from].state != RemoteOffer::Missing) {
        done += offer->items[from].size;
        from++;
    }
    if (from == offer->items.size()) {
        m_Files->fetchEnded(offer, true);
        return;
    }

    m_FetchOffer = offer;
    m_FetchHeard = RemoteFiles::now();
    m_ReceiveIndex = -1;
    m_ReceiveRun = ++m_RunCounter;
    m_RunSeen = false;
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->fetchActive = true;
        m_Fetch->bytesDone = done;
        m_Fetch->bytesTotal = offer->total;
    }
    if (m_FetchTimer == nullptr) {
        m_FetchTimer = new QTimer(this);
        connect(m_FetchTimer, &QTimer::timeout, this, &ClipWorker::onFetchTimer);
    }
    m_FetchTimer->start(1000);

    qInfo() << "Clipboard: paste requested, downloading" << offer->items.size() << "item(s) from" << from;

    QJsonObject request;
    request["t"] = "get";
    request["seq"] = (double)offer->seq;
    request["run"] = m_ReceiveRun;
    request["from"] = from;
    sendFrame(request);
}

void ClipWorker::onFetchTimer()
{
    if (!m_FetchOffer) {
        m_FetchTimer->stop();
        return;
    }

    qint64 now = RemoteFiles::now();
    if (now - m_FetchHeard > FETCH_STALL_MS) {
        qWarning() << "Clipboard: nothing comes from the other side";
        stopFetch(false);
        return;
    }

    bool idle;
    {
        QMutexLocker lock(&m_Files->mutex);
        idle = !m_FetchOffer->keep && m_FetchOffer->readers == 0 && now - m_FetchOffer->lastUse > FETCH_IDLE_MS;
    }
    // Versions before 1.8 can't be stopped
    if (idle && m_PeerCounts) {
        qInfo() << "Clipboard: nobody reads the files anymore, stopping";
        stopFetch(true);
    }
}

// Ends the download from this side
void ClipWorker::stopFetch(bool ok)
{
    QJsonObject stop;
    stop["t"] = "stop";
    stop["run"] = m_ReceiveRun;
    sendFrame(stop);
    m_FetchStopped = true;
    endFetch(ok);
}

// The file that was being received ends here, complete or not
void ClipWorker::closeReceived()
{
    m_ReceiveFile.close();
    if (m_FetchOffer && m_ReceiveIndex >= 0 && m_ReceiveLeft > 0 && !m_FetchStopped) {
        // The other side has gone on to the next one: it became shorter there
        m_Files->setState(m_FetchOffer, m_ReceiveIndex, RemoteOffer::Failed);
    }
    m_ReceiveIndex = -1;
}

void ClipWorker::endFetch(bool ok)
{
    RemoteOfferPtr offer = m_FetchOffer;
    if (ok || m_FetchStopped) {
        closeReceived();
    }
    m_ReceiveFile.close();
    m_ReceiveIndex = -1;
    m_FetchStopped = false;
    m_FetchOffer.reset();
    {
        QMutexLocker lock(&m_Fetch->mutex);
        m_Fetch->fetchActive = false;
        qInfo() << "Clipboard: download" << (ok ? "finished," : "failed,") << m_Fetch->bytesDone << "bytes";
    }
    m_Files->fetchEnded(offer, ok);
    nextFetch();
}

// ---------------------------------------------------------------------------
// Clipboard side
// ---------------------------------------------------------------------------

#ifndef Q_OS_WIN32
// Files that are still on the other computer, for systems that know files by
// their paths
class RemoteFilesMime : public QMimeData
{
public:
    // "paths" is empty when files can't be read on demand here
    RemoteFilesMime(ClipLink* link, RemoteFilesPtr files, const RemoteOfferPtr& offer, const QStringList& paths)
        : m_Link(link), m_Files(files), m_Offer(offer), m_Paths(paths) {}

    ~RemoteFilesMime() override
    {
        m_Files->release(m_Offer);
    }

    QStringList formats() const override
    {
        return QStringList() << MIME_MARK << "text/uri-list" << "x-special/gnome-copied-files";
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
        if (!formats().contains(mimeType)) {
            return QVariant();
        }

        // Text fields of our own window look at every new clipboard to see if
        // there is text to paste, and Qt offers them the file list as text.
        // That is not a paste. Other programs get the data as raw bytes.
        if (type.id() != QMetaType::QByteArray) {
            return QVariant();
        }

        QStringList paths = m_Paths;
        if (paths.isEmpty()) {
            // This blocks until the files are here
            if (m_Link.isNull() || !m_Files->fetchAll(m_Offer, paths, m_Link->tick)) {
                return QVariant();
            }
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
    RemoteFilesPtr m_Files;
    RemoteOfferPtr m_Offer;
    QStringList m_Paths;
};
#endif

ClipLink::ClipLink(QObject* parent)
    : QObject(parent), m_Files(std::make_shared<RemoteFiles>())
{
#ifdef Q_OS_WIN32
    m_Ole.reset(new OleFiles(m_Files));
#endif

    m_Worker = new ClipWorker(&m_Fetch, m_Files);
    ClipWorker* worker = m_Worker;
    m_Files->setNeed([worker](RemoteOfferPtr offer) {
        QMetaObject::invokeMethod(worker, [worker, offer]() { worker->requestFiles(offer); }, Qt::QueuedConnection);
    });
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
    // The files go together with the connection
    takeFilesOff();
    m_Files->setNeed(nullptr);
#ifdef Q_OS_WIN32
    m_Ole.reset();
#endif

    QMetaObject::invokeMethod(m_Worker, "stop", Qt::BlockingQueuedConnection);
    m_Thread.quit();
    m_Thread.wait();
}

// Files that can't be fetched anymore have no place on the clipboard
void ClipLink::takeFilesOff()
{
    if (qGuiApp == nullptr) {
        // The program is ending, and the clipboard is gone before us
        return;
    }
#ifdef Q_OS_WIN32
    if (m_Ole) {
        m_Ole->publish(nullptr);
    }
#else
    const QMimeData* mimeData = QGuiApplication::clipboard()->mimeData();
    if (dynamic_cast<const RemoteFilesMime*>(mimeData) != nullptr) {
        QGuiApplication::clipboard()->clear();
    }
#endif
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
        takeFilesOff();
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
    if (m_Fetch.fetchActive || m_Fetch.dropActive) {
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

#ifdef Q_OS_WIN32
    if (OleFiles::onClipboard()) {
        return;
    }
#endif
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
            // The same text copied after this is news again
            m_LastText.clear();
            m_LastImage = QImage();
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
        m_LastImage = QImage();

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
        m_LastText.clear();

        // Packing a picture takes a while, this thread has better things to do
        QMetaObject::invokeMethod(m_Worker, "sendImage", Qt::QueuedConnection, Q_ARG(QImage, image));
    }
}

void ClipLink::onOfferReceived(QString kind, QByteArray payload, QImage image, RemoteOfferPtr offer, QStringList paths)
{
    if (!m_ShareClipboard || (offer && offer->gone)) {
        if (offer) {
            m_Files->release(offer);
        }
        return;
    }

    m_LastText.clear();
    m_LastImage = QImage();

    if (kind == "files") {
#ifdef Q_OS_WIN32
        Q_UNUSED(paths);
        m_Ole->publish(offer);
#else
        // Without paths the files will be here only as a whole, under their
        // own names, and whoever pastes them reads them in its own time
        offer->keep = paths.isEmpty();
        QGuiApplication::clipboard()->setMimeData(new RemoteFilesMime(this, m_Files, offer, paths));
#endif
        return;
    }

    QMimeData* mimeData = new QMimeData();
    if (kind == "text") {
        m_LastText = QString::fromUtf8(payload);
        mimeData->setText(m_LastText);
    }
    else if (kind == "image") {
        m_LastImage = image;
        mimeData->setImageData(image);
    }
    else {
        delete mimeData;
        return;
    }
    mimeData->setData(MIME_MARK, "1");
#ifdef Q_OS_WIN32
    m_Ole->forgetPending();
#endif
    QGuiApplication::clipboard()->setMimeData(mimeData);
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
    else if (verb == "image") {
        // Width and height, noisy enough not to pack into nothing
        QImage image(argument.section(' ', 0, 0).toInt(), argument.section(' ', 1, 1).toInt(), QImage::Format_RGB32);
        for (int y = 0; y < image.height(); y++) {
            for (int x = 0; x < image.width(); x++) {
                image.setPixel(x, y, qRgb(x ^ y, x * y / 7, x + y));
            }
        }
        clipboard->setImage(image);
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
        result += "\nformats:" + (mimeData != nullptr ? mimeData->formats().join(',') : QString());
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
