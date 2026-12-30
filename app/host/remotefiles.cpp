#include "remotefiles.h"

#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QThreadPool>

#include <chrono>

RemoteOffer::~RemoteOffer()
{
    if (keep || dir.isEmpty()) {
        return;
    }
    // May be a lot of files, and nobody should wait for that
    QString path = dir;
    QThreadPool::globalInstance()->start([path]() {
        QDir(path).removeRecursively();
        // The common folder goes with the last one
        QDir().rmdir(QFileInfo(path).absolutePath());
    });
}

QString RemoteOffer::path(int index) const
{
    return dir + "/" + (keep ? items[index].name : QString::number(index));
}

qint64 RemoteFiles::now()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
}

void RemoteFiles::setNeed(std::function<void(RemoteOfferPtr)> need)
{
    QMutexLocker lock(&mutex);
    m_Need = std::move(need);
}

void RemoteFiles::setWake(std::function<void()> wake)
{
    QMutexLocker lock(&mutex);
    m_Wake = std::move(wake);
}

// With the mutex held
void RemoteFiles::changed()
{
    m_Cond.wakeAll();
    if (m_Wake) {
        m_Wake();
    }
}

std::shared_ptr<RemoteReader> RemoteFiles::open(const RemoteOfferPtr& offer, int index)
{
    auto reader = std::make_shared<RemoteReader>();
    reader->offer = offer;
    reader->index = index;

    QMutexLocker lock(&mutex);
    reader->failures = offer->failures;
    offer->readers++;
    offer->lastUse = now();
    return reader;
}

void RemoteFiles::close(const std::shared_ptr<RemoteReader>& reader)
{
    QMutexLocker lock(&mutex);
    reader->offer->readers--;
    reader->offer->lastUse = now();
}

int RemoteFiles::read(RemoteReader& reader, qint64 offset, char* out, int size)
{
    const RemoteOfferPtr& offer = reader.offer;
    {
        QMutexLocker lock(&mutex);
        const RemoteOffer::Item& item = offer->items[reader.index];

        offer->lastUse = now();
        if (offset >= item.size || size <= 0) {
            return 0;
        }
        if (offset >= item.got) {
            if (item.state == RemoteOffer::Failed || offer->gone || reader.failures != offer->failures) {
                return Broken;
            }
            if (!offer->wanted) {
                if (!m_Need) {
                    return Broken;
                }
                offer->wanted = true;
                m_Need(offer);
            }
            return Wait;
        }
        size = (int)qMin<qint64>(size, item.got - offset);
    }

    // What has been counted as received is on the disk
    if (!reader.file.isOpen()) {
        reader.file.setFileName(offer->path(reader.index));
        if (!reader.file.open(QIODevice::ReadOnly | QIODevice::Unbuffered)) {
            qWarning() << "Clipboard: can't read back" << reader.file.fileName();
            return Broken;
        }
    }
    if (!reader.file.seek(offset)) {
        return Broken;
    }
    qint64 count = reader.file.read(out, size);
    return count > 0 ? (int)count : (int)Broken;
}

bool RemoteFiles::fetchAll(const RemoteOfferPtr& offer, QStringList& paths, const std::function<void()>& tick)
{
    QMutexLocker lock(&mutex);
    int failures = offer->failures;

    for (;;) {
        bool missing = false;
        for (const RemoteOffer::Item& item : std::as_const(offer->items)) {
            if (item.state == RemoteOffer::Failed) {
                return false;
            }
            missing = missing || item.state != RemoteOffer::Ready;
        }
        if (!missing) {
            break;
        }
        if (offer->gone || offer->failures != failures || !m_Need) {
            return false;
        }
        if (!offer->wanted) {
            offer->wanted = true;
            m_Need(offer);
        }

        m_Cond.wait(&mutex, 250);
        if (tick) {
            lock.unlock();
            tick();
            lock.relock();
        }
    }

    paths.clear();
    for (const QString& name : std::as_const(offer->top)) {
        paths << offer->dir + "/" + name;
    }
    return !paths.isEmpty();
}

void RemoteFiles::finished(const RemoteOfferPtr& offer)
{
    QMutexLocker lock(&mutex);
    offer->lastUse = 0;
}

void RemoteFiles::release(const RemoteOfferPtr& offer)
{
    QMutexLocker lock(&mutex);
    offer->released = true;
    changed();
}

void RemoteFiles::received(const RemoteOfferPtr& offer, int index, qint64 bytes)
{
    QMutexLocker lock(&mutex);
    RemoteOffer::Item& item = offer->items[index];
    item.got += bytes;
    if (item.got >= item.size) {
        item.state = RemoteOffer::Ready;
    }
    changed();
}

void RemoteFiles::setState(const RemoteOfferPtr& offer, int index, RemoteOffer::State state)
{
    QMutexLocker lock(&mutex);
    offer->items[index].state = state;
    changed();
}

void RemoteFiles::restart(const RemoteOfferPtr& offer, int index)
{
    QMutexLocker lock(&mutex);
    offer->items[index].state = RemoteOffer::Missing;
    offer->items[index].got = 0;
}

void RemoteFiles::fetchEnded(const RemoteOfferPtr& offer, bool ok)
{
    QMutexLocker lock(&mutex);
    offer->wanted = false;
    if (!ok) {
        // Whoever reads now is told so. Who comes later may try again.
        offer->failures++;
    }
    changed();
}

void RemoteFiles::setGone(const RemoteOfferPtr& offer)
{
    QMutexLocker lock(&mutex);
    offer->gone = true;
    offer->wanted = false;
    changed();
}
