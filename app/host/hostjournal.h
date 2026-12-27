#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>

// BoxoLight: the journal of connections.
//
// Two lists, each a small JSON file: who connected to this computer (kept by
// the background process) and where this computer connected to (kept by the
// windows). An entry:
//
//   { "id", "t": ms, "name", "user", "address", "trusted",
//     "result": "allowed|session|declined|timeout|attempts|failed",
//     "how": "button|code|password|totp|password-own|totp-own|none",
//     "start": ms, "end": ms, "ended": "kicked", "text": "why it failed" }
namespace HostJournal
{
    QString incomingPath();
    QString outgoingPath();

    // Adds an entry (id and time are filled in) and returns its id
    QString add(const QString& path, QJsonObject entry);
    // Changes the entry with this id, if it is still there
    void update(const QString& path, const QString& id, const std::function<void(QJsonObject&)>& change);
    // The newest first
    QJsonArray load(const QString& path);
    void clear(const QString& path);
    // Sessions that never got their end written (the program was killed)
    void closeOpen(const QString& path);
}
