#pragma once

#include <QDebug>

#include <QObject>
#include <QHash>
#include <functional>
#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QMutex>
#include <QPointer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QVector>
#include <QWaitCondition>

class QSslServer;
class QSslSocket;

// BoxoLight clipboard channel.
//
// Two BoxoLight processes - the one showing the stream and the agent on the
// computer being controlled - keep one TLS connection next to the stream and
// tell each other what is on the clipboard. Text and pictures travel right
// away. For files only the list travels; the contents are requested when
// somebody actually pastes.
//
// Both ends prove who they are with the certificates Sunshine and the client
// exchanged while pairing, so only paired devices can talk to the agent.

// State of a file download, shared between the thread that asked for the
// files (and is blocked inside a paste) and the network thread.
struct ClipFetchState
{
    enum Status { Idle, Running, Done, Failed };

    QMutex mutex;
    QWaitCondition cond;
    quint64 seq = 0;
    Status status = Idle;
    QStringList paths;
    qint64 bytesDone = 0;
    qint64 bytesTotal = 0;

    // Files going the other way (somebody pastes there, or we dropped them)
    bool sendActive = false;
    qint64 sendDone = 0;
    qint64 sendTotal = 0;

    // Files dropped on the other side arriving here
    bool dropActive = false;

    // What the host told about itself (client side)
    int peerScreens = 0;
    QSize peerScreen;       // pixels of its main screen
    int peerPrivacy = -1;   // the privacy mode: -1 it has none, 0 off, 1 on
};

// Network side. Lives in its own thread.
class ClipWorker : public QObject
{
    Q_OBJECT

public:
    explicit ClipWorker(ClipFetchState* fetchState);
    ~ClipWorker();

public slots:
    void startServer(int port, QString certPath, QString keyPath, QString statePath);
    void startClient(QString host, int port, QByteArray certPem, QByteArray keyPem, QByteArray serverCertPem);
    void stop();

    // Tell the other side about new clipboard contents
    void sendOffer(QJsonObject header, QByteArray payload);
    void sendFilesOffer(QStringList paths);

    // Download the files of the offer the other side made
    void requestFiles(quint64 seq);

    // Push files to the other side right away (they were dropped on the
    // stream). They land in its Downloads folder.
    void sendDrop(QStringList paths);

    // Ask the host to do something ("lock")
    void sendCommand(QString command);

    // Tell the client about this computer
    void sendInfo(QJsonObject info);

    // The request to forget a device was dealt with: tell it so
    void finishForget(quint64 id);

    // Answer a device that asks to be let in (see guestMessage)
    void guestSend(quint64 id, QJsonObject message, bool close);
    // Host side: the session is over for the device that holds the link
    void dropPeer() { qInfo() << "Clipboard: closing the link"; dropSocket(); }

    // Client side: whether what is copied is shared at all
    void setShareClipboard(bool share) { m_ShareClipboard = share; }

signals:
    // A device (its certificate, PEM) is about to pair again and asks to have
    // its old pairing and unanswered requests removed. "known" - it is paired.
    void forgetRequested(quint64 id, QByteArray certPem, QString address, bool known);
    // A device, paired or not, asks to be let in ("auth") and talks to
    // whoever decides. The certificate is the one it proved to own.
    void guestMessage(quint64 id, QJsonObject message, QByteArray certPem, QString address);
    void guestClosed(quint64 id);
    // The device of the session that has just connected
    void linkPeer(QByteArray certPem, QString address);
    void offerReceived(QJsonObject header, QByteArray payload);
    void linkChanged(bool up);
    void dropReceived(QString directory, int count);
    void dropSent(bool ok);
    void commandReceived(QString command);

private slots:
    void onNewConnection();
    void onEncrypted();
    void onReadyRead();
    void onDisconnected();
    void onBytesWritten();
    void connectToServer();

private:
    struct LocalFile {
        QString rel;
        QString path;
        qint64 size;
        bool dir;
    };

    struct Knock {
        QSslSocket* socket;
        bool known;
        bool asked = false;
    };
    enum { MAX_STRANGERS = 6 };

    struct Guest {
        QSslSocket* socket;
        QByteArray buffer;
    };
    enum { MAX_GUESTS = 12, MAX_GUESTS_PER_ADDRESS = 3 };

    void onGuestRead(quint64 id);
    void closeGuest(quint64 id);
    void onKnock(QSslSocket* socket, bool timedOut);
    void closeKnock(QSslSocket* socket);
    void processBuffer();
    void adoptSocket(QSslSocket* socket);
    void dropSocket();
    void sendFrame(const QJsonObject& header, const QByteArray& payload = QByteArray());
    void handleFrame(const QJsonObject& header, const QByteArray& payload);
    void pumpSend();
    void finishFetch(bool ok);
    bool peerAllowed(const QSslCertificate& certificate);
    QString receivePath(const QString& rel);
    bool collectFiles(const QStringList& paths, QVector<LocalFile>& files, QJsonObject& header);
    void startSending(bool drop, quint64 seq);
    void endSending(bool ok);
    void endDropReceive(bool ok);

    ClipFetchState* m_Fetch;

    bool m_IsServer = false;
    QSslServer* m_Server = nullptr;
    QSslSocket* m_Socket = nullptr;
    bool m_Up = false;
    QByteArray m_Buffer;

    // Client mode
    QString m_Host;
    int m_Port = 0;
    QSslConfiguration m_ClientConfig;
    QSslCertificate m_ExpectedServerCert;
    QTimer* m_ReconnectTimer = nullptr;
    int m_FailedAttempts = 0;

    // Server mode
    QString m_StatePath;
    QVector<Knock> m_Knocks;
    QHash<quint64, QSslSocket*> m_Forgets;
    QHash<quint64, Guest> m_Guests;
    bool m_ShareClipboard = true;
    quint64 m_ForgetSeq = 0;
    bool m_FetchActive = false;

    // What we offered
    quint64 m_LocalSeq = 0;
    QJsonObject m_LastOfferHeader;
    QByteArray m_LastOfferPayload;
    QVector<LocalFile> m_LocalFiles;

    // Files being sent
    bool m_Sending = false;
    quint64 m_SendSeq = 0;
    int m_SendIndex = 0;
    QFile m_SendFile;
    bool m_SendIsDrop = false;

    // Files dropped here, on their way to the other side
    quint64 m_DropSeq = 0;
    QVector<LocalFile> m_DropFiles;
    qint64 m_DropTotal = 0;

    // Files dropped there, on their way to us
    bool m_DropReceiving = false;
    quint64 m_DropRemoteSeq = 0;
    QJsonObject m_DropOffer;
    QString m_DropDir;
    QHash<QString, QString> m_DropNames;

    // What the other side offered and the download of it
    quint64 m_RemoteSeq = 0;
    QJsonObject m_RemoteOffer;
    QString m_ReceiveRoot;
    QString m_ReceiveDir;
    QFile m_ReceiveFile;
    qint64 m_ReceiveLeft = 0;
};

// Clipboard side. Lives in the main thread, owns the worker.
class ClipLink : public QObject
{
    Q_OBJECT

public:
    explicit ClipLink(QObject* parent = nullptr);
    ~ClipLink();

    void startServer(int port, QString certPath, QString keyPath, QString statePath);
    void startClient(QString host, int port, QByteArray certPem, QByteArray keyPem, QByteArray serverCertPem);

    bool isUp() const { return m_Up; }
    QJsonObject m_HostInfo;

    // Server side: answer to forgetRequested()
    void finishForget(quint64 id);
    // Server side: answer to guestMessage()
    void guestSend(quint64 id, QJsonObject message, bool close = false);
    void dropPeer();
    // Client side: keep the connection (the host tells the session by it)
    // but don't share what is copied
    void setShareClipboard(bool share);
    // Client side, before pairing; "done" is called on the thread of "context"
    static void forgetDevice(QString host, int port, QByteArray certPem, QByteArray keyPem,
                             QObject* context, std::function<void()> done);

    // Client side: send the files to the host's Downloads folder
    void sendDrop(QStringList paths);
    // Client side: ask the host to do something ("lock")
    void sendCommand(QString command);
    // Client side: how many screens the host has (0 - not known)
    int peerScreens();
    QSize peerScreen();
    int peerPrivacy();

    // Host side: more to tell the one who connects, besides the number of
    // screens. Sent right away if somebody is connected.
    void setHostInfo(QJsonObject info);

    // Is a file transfer going on, and how far is it (0..1, or -1 if unknown)
    bool transfer(QString& text, double& fraction);

    // Called every now and then while a paste blocks the main thread
    std::function<void()> tick;

    // Blocks until the files of the given remote offer are on disk.
    // Called from inside a paste.
    bool fetchFiles(quint64 seq, QStringList& paths);

    // The stream takes over the main thread and Qt's event loop stops there.
    // This lets the clipboard keep working meanwhile.
    void pump();

signals:
    void dropReceived(QString directory, int count);
    void dropSent(bool ok);
    void forgetRequested(quint64 id, QByteArray certPem, QString address, bool known);
    void guestMessage(quint64 id, QJsonObject message, QByteArray certPem, QString address);
    void guestClosed(quint64 id);
    // Host side: the connected device said something to the agent ("reconnect")
    void hostCommand(QString command);
    void linkPeer(QByteArray certPem, QString address);
    void linkChanged(bool up);

private slots:
    void onCommandReceived(QString command);
    void onClipboardChanged();
    void onOfferReceived(QJsonObject header, QByteArray payload);
    void onLinkChanged(bool up);
    void runTestCommand();

private:
    QThread m_Thread;
    ClipWorker* m_Worker;
    ClipFetchState m_Fetch;
    bool m_Up = false;
    bool m_IsServer = false;
    bool m_ShareClipboard = true;
    QString m_LastText;
    QImage m_LastImage;
    QTimer* m_TestTimer = nullptr;
    QString m_TestDir;
};
