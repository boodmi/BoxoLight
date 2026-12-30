#pragma once

#include "remotefiles.h"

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
#include <QQueue>
#include <QVector>

class QSslServer;
class QSslSocket;

// BoxoLight clipboard channel.
//
// Two BoxoLight processes - the one showing the stream and the agent on the
// computer being controlled - keep one TLS connection next to the stream and
// tell each other what is on the clipboard. Text and pictures travel right
// away. For files only the list travels; the contents are requested when
// somebody actually pastes (see remotefiles.h).
//
// Both ends prove who they are with the certificates Sunshine and the client
// exchanged while pairing, so only paired devices can talk to the agent.

// What the network thread is busy with, for the others to show
struct ClipFetchState
{
    QMutex mutex;

    // Files being pasted here
    bool fetchActive = false;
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
    ClipWorker(ClipFetchState* fetchState, RemoteFilesPtr files);
    ~ClipWorker();

public slots:
    void startServer(int port, QString certPath, QString keyPath, QString statePath);
    void startClient(QString host, int port, QByteArray certPem, QByteArray keyPem, QByteArray serverCertPem);
    void stop();

    // Tell the other side about new clipboard contents
    void sendOffer(QJsonObject header, QByteArray payload);
    void sendFilesOffer(QStringList paths);

    // A picture was copied
    void sendImage(QImage image);

    // Download the files of the offer the other side made
    void requestFiles(RemoteOfferPtr offer);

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
    // "image" for a picture. For files: the offer, and the paths where they
    // can be read if this system wants paths.
    void offerReceived(QString kind, QByteArray payload, QImage image, RemoteOfferPtr offer, QStringList paths);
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
    void onFetchTimer();

private:
    struct LocalFile {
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
    RemoteOfferPtr makeOffer(const QJsonObject& header);
    void beginFetch(const RemoteOfferPtr& offer);
    void endFetch(bool ok);
    void stopFetch(bool ok);
    void refuseDrop();
    void nextFetch();
    void closeReceived();
    void acknowledge(bool all);
    void onAck(const QJsonObject& header);
    bool canSend() const;
    bool peerAllowed(const QSslCertificate& certificate);
    QString receivePath(const QString& rel);
    bool collectFiles(const QStringList& paths, QVector<LocalFile>& files, QJsonObject& header);
    void startSending(bool drop, const QJsonObject& request);
    void endSending(bool ok);
    void endDropReceive(bool ok);

    ClipFetchState* m_Fetch;
    RemoteFilesPtr m_Files;
#ifdef Q_OS_LINUX
    std::unique_ptr<FuseFiles> m_Fuse;
#endif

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
    quint64 m_ForgetSeq = 0;

    // What we offered
    quint64 m_LocalSeq = 0;
    QJsonObject m_LastOfferHeader;
    QByteArray m_LastOfferPayload;
    QVector<LocalFile> m_LocalFiles;

    // Files being sent. The list is a copy: something else may be copied
    // here while the files are on their way.
    bool m_Sending = false;
    quint64 m_SendSeq = 0;
    QVector<LocalFile> m_SendFiles;
    int m_SendIndex = 0;
    QFile m_SendFile;
    qint64 m_SendLeft = 0;
    bool m_SendIsDrop = false;
    // A request that came while something else was being sent
    QJsonObject m_NextGet;

    // Pacing. The receiver tells how much it got ("ack"), and from that it is
    // seen how long the data stands in queues on the way. The picture goes
    // through the same queues, so they are kept short. Versions before 1.8
    // don't acknowledge (m_SendRun is 0 then).
    struct SentMark {
        qint64 bytes;
        qint64 time;
    };
    int m_SendRun = 0;
    qint64 m_SentBytes = 0;
    qint64 m_AckedBytes = 0;
    qint64 m_Window = 0;
    bool m_SlowStart = true;
    bool m_LastBytes = false;   // all is sent, waiting to hear that it is there
    qint64 m_BaseDelay = -1;
    qint64 m_NextBaseDelay = -1;
    qint64 m_BaseDelayTime = 0;
    QQueue<SentMark> m_SentMarks;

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

    // What the other side offered
    QVector<std::weak_ptr<RemoteOffer>> m_Offers;
    QString m_ReceiveRoot;

    // The download that goes on and those that wait for it
    RemoteOfferPtr m_FetchOffer;
    QQueue<RemoteOfferPtr> m_FetchQueue;
    QTimer* m_FetchTimer = nullptr;
    qint64 m_FetchHeard = 0;
    int m_ReceiveIndex = -1;
    bool m_FetchStopped = false;
    // Downloads are numbered, so that what is left of a stopped one isn't
    // taken for the next one. The other side repeats the number (since 1.8).
    int m_RunCounter = 0;
    int m_ReceiveRun = 0;
    bool m_PeerCounts = false;
    bool m_RunSeen = false;
    qint64 m_RunBytes = 0;
    qint64 m_RunAcked = 0;

    // The file being received, from a paste or a drop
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

    // Only for systems where files can't be read on demand: called every now
    // and then while a paste blocks the main thread
    std::function<void()> tick;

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
    void onOfferReceived(QString kind, QByteArray payload, QImage image, RemoteOfferPtr offer, QStringList paths);
    void onLinkChanged(bool up);
    void runTestCommand();

private:
    void takeFilesOff();

    QThread m_Thread;
    ClipWorker* m_Worker;
    ClipFetchState m_Fetch;
    RemoteFilesPtr m_Files;
#ifdef Q_OS_WIN32
    std::unique_ptr<OleFiles> m_Ole;
#endif
    bool m_Up = false;
    bool m_IsServer = false;
    bool m_ShareClipboard = true;
    QString m_LastText;
    QImage m_LastImage;
    QTimer* m_TestTimer = nullptr;
    QString m_TestDir;
};
