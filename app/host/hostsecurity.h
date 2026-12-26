#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QSslCertificate>
#include <QString>

#include <functional>

// BoxoLight: who may connect to this computer and what they have to show.
//
// The streaming engine only knows "paired" and lets a paired device in without
// a word, so its pairing is handed out by the agent for one session at a time.
// What decides is kept here: the devices the user trusts, the password and the
// authenticator (TOTP) secret, for everybody and per device.
namespace HostSecurity
{
    // --- The store (trust.json in the host directory) ---
    //
    // {
    //   "general": { "password": {"salt","key","iter"}, "totp": "BASE32" },
    //   "devices": { "<fingerprint>": { "name","user","address","lastSeen",
    //                                   "trusted", "policy": "general|own|none",
    //                                   "password": {...}, "totp": "BASE32" } }
    // }
    QJsonObject load();
    // Reads, lets the function change, writes. Safe against the other process.
    bool modify(const std::function<void(QJsonObject&)>& change);

    QString fingerprint(const QSslCertificate& certificate);

    // --- Passwords ---
    QJsonObject makePassword(const QString& password);
    // What both sides feed to the key exchange for a password: the client
    // derives it from what was typed and the salt the host sent
    QByteArray passwordSecret(const QString& password, const QString& saltHex, int iterations);
    QByteArray storedPasswordSecret(const QJsonObject& entry);

    // --- Authenticator app (TOTP, RFC 6238: SHA-1, 6 digits, 30 seconds) ---
    QString newTotpSecret();
    QString totpCode(const QString& secretBase32, qint64 step);
    qint64 totpStep();
    QString totpUri(const QString& secretBase32, const QString& account);

    QString randomDigits(int count);

    // --- Password-authenticated key exchange (SPAKE2 over P-256) ---
    //
    // Proves that both sides know the same short secret (the code from the
    // host's screen, a password) without sending anything it could be guessed
    // from: whoever listens or sits in the middle gets one guess per attempt,
    // made online, and nothing to try the rest against.
    class Pake
    {
    public:
        explicit Pake(bool server);
        ~Pake();

        // Our message for the other side (empty on failure)
        QByteArray start(const QByteArray& secret);
        // Takes the other side's message. "context" is what both must agree
        // on besides the secret (the certificates of the connection).
        bool finish(const QByteArray& peerMessage, const QByteArray& context);

        // Proofs that the keys match: ours to send, theirs to check
        QByteArray confirmation(bool ofServer) const;

    private:
        struct Data;
        Data* d;
    };
}
