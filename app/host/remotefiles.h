#pragma once

#include <QFile>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVector>
#include <QWaitCondition>

#include <functional>
#include <memory>

// BoxoLight: files that were copied on the other computer.
//
// Copying moves nothing but the list of names and sizes. The files show up on
// this computer's clipboard as if they were here, and their contents start to
// travel when a program reads them, which is what a file manager does on
// paste. It reads in its own time and shows its own progress, so no window of
// ours waits for anything.
//
//  Windows: "virtual files" of the clipboard (OleFiles)
//  Linux:   a small read-only file system of our own (FuseFiles)
//  others:  RemoteFiles::fetchAll(), which blocks inside the paste

struct RemoteOffer
{
    enum State { Missing, Ready, Failed };

    struct Item {
        QString name;       // relative, cleaned, "/" between the parts
        qint64 size = 0;
        qint64 modified = 0; // seconds, 0 - not known
        bool dir = false;
        State state = Missing;
        qint64 got = 0;     // bytes that are on the disk already
    };

    ~RemoteOffer();

    // Where the contents of an item are kept
    QString path(int index) const;

    // Set once
    quint64 key = 0;        // unique in this process
    quint64 seq = 0;        // the number the other side gave it
    QString dir;
    qint64 total = 0;
    QStringList top;        // what was copied: names without the insides of folders

    // Under the mutex of RemoteFiles
    QVector<Item> items;    // (only state and got ever change)
    bool keep = false;      // real names in "dir", and they stay after us
    bool gone = false;      // the other side can't be asked anymore
    bool released = false;  // not on the clipboard anymore
    bool wanted = false;    // the download was asked for
    int failures = 0;
    int readers = 0;
    qint64 lastUse = 0;
};
typedef std::shared_ptr<RemoteOffer> RemoteOfferPtr;

// One program reading one file
struct RemoteReader
{
    RemoteOfferPtr offer;
    int index = -1;
    int failures = 0;
    QFile file;
};

// The common state of the offers. Any thread may call it.
class RemoteFiles
{
public:
    enum { Wait = -1, Broken = -2 };

    static qint64 now();

    std::shared_ptr<RemoteReader> open(const RemoteOfferPtr& offer, int index);
    void close(const std::shared_ptr<RemoteReader>& reader);
    // As much as there is (up to size), 0 at the end, or Wait or Broken.
    // Never blocks for the network; asks for the download if needed.
    int read(RemoteReader& reader, qint64 offset, char* out, int size);

    // Blocks until everything is on the disk
    bool fetchAll(const RemoteOfferPtr& offer, QStringList& paths, const std::function<void()>& tick);

    // A program reported that it is done with the files
    void finished(const RemoteOfferPtr& offer);
    // Not on the clipboard anymore
    void release(const RemoteOfferPtr& offer);

    // For the one who downloads
    void received(const RemoteOfferPtr& offer, int index, qint64 bytes);
    void setState(const RemoteOfferPtr& offer, int index, RemoteOffer::State state);
    void restart(const RemoteOfferPtr& offer, int index);
    void fetchEnded(const RemoteOfferPtr& offer, bool ok);
    void setGone(const RemoteOfferPtr& offer);

    void setNeed(std::function<void(RemoteOfferPtr)> need);
    void setWake(std::function<void()> wake);

    QMutex mutex;

private:
    void changed();

    QWaitCondition m_Cond;
    std::function<void(RemoteOfferPtr)> m_Need;
    std::function<void()> m_Wake;
};
typedef std::shared_ptr<RemoteFiles> RemoteFilesPtr;

#ifdef Q_OS_LINUX
// Shows the offers as folders of a read-only file system
class FuseFiles : public QThread
{
public:
    explicit FuseFiles(RemoteFilesPtr files);
    ~FuseFiles();

    // Is there a folder to show things in? Tries once.
    bool mount();
    // The paths of what was copied
    QStringList publish(const RemoteOfferPtr& offer);

protected:
    void run() override;

private:
    struct Private;
    std::unique_ptr<Private> d;
};
#endif

#ifdef Q_OS_WIN32
// Owns the clipboard while remote files are on it. A thread of its own:
// other programs call into the thread that put the data there.
class OleFiles : public QThread
{
public:
    explicit OleFiles(RemoteFilesPtr files);
    ~OleFiles();

    // Replaces what's on the clipboard. Null: takes our files off it.
    void publish(RemoteOfferPtr offer);
    // Another thing is about to be put there
    void forgetPending();

    // Is what's on the clipboard now ours?
    static bool onClipboard();

protected:
    void run() override;

private:
    struct Private;
    std::unique_ptr<Private> d;
};
#endif
