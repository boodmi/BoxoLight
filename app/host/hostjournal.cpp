#include "hostjournal.h"
#include "hostconfig.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>

// Enough for months of use, and the file stays small
#define JOURNAL_MAX 500

QString HostJournal::incomingPath()
{
    return HostConfig::hostDir() + "/journal.json";
}

QString HostJournal::outgoingPath()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + "/journal-out.json";
}

static QJsonArray read(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonArray();
    }
    return QJsonDocument::fromJson(file.readAll()).array();
}

// Several windows may write at once: each change is read-change-write under a lock
static void modify(const QString& path, const std::function<void(QJsonArray&)>& change)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QLockFile lock(path + ".lock");
    lock.setStaleLockTime(5000);
    if (!lock.tryLock(2000)) {
        return;
    }

    QJsonArray entries = read(path);
    change(entries);
    while (entries.size() > JOURNAL_MAX) {
        entries.removeFirst();
    }

    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(entries).toJson(QJsonDocument::Compact));
        file.commit();
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    }
}

QString HostJournal::add(const QString& path, QJsonObject entry)
{
    QString id = QString::number(QDateTime::currentMSecsSinceEpoch(), 36) +
            QString::number(QRandomGenerator::global()->generate(), 36);
    entry["id"] = id;
    entry["t"] = (double)QDateTime::currentMSecsSinceEpoch();
    modify(path, [&](QJsonArray& entries) {
        entries.append(entry);
    });
    return id;
}

void HostJournal::update(const QString& path, const QString& id, const std::function<void(QJsonObject&)>& change)
{
    if (id.isEmpty()) {
        return;
    }
    modify(path, [&](QJsonArray& entries) {
        for (int i = entries.size() - 1; i >= 0; i--) {
            QJsonObject entry = entries[i].toObject();
            if (entry["id"].toString() == id) {
                change(entry);
                entries[i] = entry;
                break;
            }
        }
    });
}

QJsonArray HostJournal::load(const QString& path)
{
    QJsonArray entries = read(path);
    QJsonArray newestFirst;
    for (int i = entries.size() - 1; i >= 0; i--) {
        newestFirst.append(entries[i]);
    }
    return newestFirst;
}

void HostJournal::clear(const QString& path)
{
    modify(path, [](QJsonArray& entries) {
        entries = QJsonArray();
    });
}

void HostJournal::closeOpen(const QString& path)
{
    modify(path, [](QJsonArray& entries) {
        for (int i = 0; i < entries.size(); i++) {
            QJsonObject entry = entries[i].toObject();
            if (entry["result"].toString() == "session" && !entry.contains("end")) {
                // When it ended is not known
                entry["end"] = entry["start"];
                entry["ended"] = "unknown";
                entries[i] = entry;
            }
        }
    });
}
