#include "hostsecurity.h"
#include "hostconfig.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QLockFile>
#include <QMessageAuthenticationCode>
#include <QPasswordDigestor>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QUrl>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/obj_mac.h>

#define PBKDF2_ITERATIONS 120000

namespace HostSecurity
{

static QString storePath()
{
    return HostConfig::hostDir() + "/trust.json";
}

QJsonObject load()
{
    QFile file(storePath());
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject();
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool modify(const std::function<void(QJsonObject&)>& change)
{
    QLockFile lock(storePath() + ".lock");
    lock.setStaleLockTime(10000);
    if (!lock.tryLock(3000)) {
        return false;
    }

    QJsonObject store = load();
    change(store);

    QSaveFile file(storePath());
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(QJsonDocument(store).toJson());
    return file.commit();
}

QString fingerprint(const QSslCertificate& certificate)
{
    return QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex());
}

static QByteArray randomBytes(int count)
{
    QByteArray bytes(count, Qt::Uninitialized);
    QRandomGenerator* generator = QRandomGenerator::system();
    for (int i = 0; i < count; i++) {
        bytes[i] = (char)generator->bounded(256);
    }
    return bytes;
}

QString randomDigits(int count)
{
    QString digits;
    QRandomGenerator* generator = QRandomGenerator::system();
    for (int i = 0; i < count; i++) {
        digits += QChar('0' + generator->bounded(10));
    }
    return digits;
}

QByteArray passwordSecret(const QString& password, const QString& saltHex, int iterations)
{
    if (iterations < 1000 || iterations > 5000000) {
        return QByteArray();
    }
    return QPasswordDigestor::deriveKeyPbkdf2(QCryptographicHash::Sha256, password.toUtf8(),
                                              QByteArray::fromHex(saltHex.toLatin1()), iterations, 32).toHex();
}

QJsonObject makePassword(const QString& password)
{
    QJsonObject entry;
    QString salt = QString::fromLatin1(randomBytes(16).toHex());
    entry["salt"] = salt;
    entry["iter"] = PBKDF2_ITERATIONS;
    entry["key"] = QString::fromLatin1(passwordSecret(password, salt, PBKDF2_ITERATIONS));
    return entry;
}

QByteArray storedPasswordSecret(const QJsonObject& entry)
{
    return entry["key"].toString().toLatin1();
}

// --- TOTP ---

static const char k_Base32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

static QString toBase32(const QByteArray& data)
{
    QString text;
    quint32 buffer = 0;
    int bits = 0;
    for (char byte : data) {
        buffer = (buffer << 8) | (quint8)byte;
        bits += 8;
        while (bits >= 5) {
            text += QChar(k_Base32[(buffer >> (bits - 5)) & 31]);
            bits -= 5;
        }
    }
    if (bits > 0) {
        text += QChar(k_Base32[(buffer << (5 - bits)) & 31]);
    }
    return text;
}

static QByteArray fromBase32(const QString& text)
{
    QByteArray data;
    quint32 buffer = 0;
    int bits = 0;
    for (QChar ch : text.toUpper()) {
        const char* position = strchr(k_Base32, ch.toLatin1());
        if (ch.isNull() || position == nullptr || *position == 0) {
            continue;
        }
        buffer = (buffer << 5) | (quint32)(position - k_Base32);
        bits += 5;
        if (bits >= 8) {
            data.append((char)((buffer >> (bits - 8)) & 255));
            bits -= 8;
        }
    }
    return data;
}

QString newTotpSecret()
{
    return toBase32(randomBytes(20));
}

qint64 totpStep()
{
    return QDateTime::currentSecsSinceEpoch() / 30;
}

QString totpCode(const QString& secretBase32, qint64 step)
{
    QByteArray counter(8, 0);
    for (int i = 7; i >= 0; i--) {
        counter[i] = (char)(step & 255);
        step >>= 8;
    }

    QByteArray mac = QMessageAuthenticationCode::hash(counter, fromBase32(secretBase32), QCryptographicHash::Sha1);
    if (mac.size() < 20) {
        return QString();
    }
    int offset = mac[19] & 15;
    quint32 value = ((quint32)(mac[offset] & 127) << 24) | ((quint32)(quint8)mac[offset + 1] << 16) |
                    ((quint32)(quint8)mac[offset + 2] << 8) | (quint32)(quint8)mac[offset + 3];
    return QString("%1").arg(value % 1000000, 6, 10, QChar('0'));
}

QString totpUri(const QString& secretBase32, const QString& account)
{
    return QString("otpauth://totp/BoxoLight:%1?secret=%2&issuer=BoxoLight")
            .arg(QString::fromLatin1(QUrl::toPercentEncoding(account)), secretBase32);
}

// --- SPAKE2 ---

struct Pake::Data
{
    bool server;
    EC_GROUP* group = nullptr;
    BN_CTX* ctx = nullptr;
    BIGNUM* order = nullptr;
    BIGNUM* scalar = nullptr;    // our random x (or y)
    BIGNUM* w = nullptr;         // the secret as a number
    EC_POINT* m = nullptr;       // blinds the client's message
    EC_POINT* n = nullptr;       // blinds the server's message
    QByteArray ours;
    QByteArray key;
};

// A point nobody knows the logarithm of: the first x coordinate on the curve
// among the hashes of a label and a counter
static EC_POINT* fixedPoint(const EC_GROUP* group, BN_CTX* ctx, const char* label)
{
    EC_POINT* point = EC_POINT_new(group);
    for (int counter = 0; counter < 1000; counter++) {
        QByteArray hash = QCryptographicHash::hash(QByteArray(label) + QByteArray::number(counter),
                                                   QCryptographicHash::Sha256);
        BIGNUM* x = BN_bin2bn((const unsigned char*)hash.constData(), hash.size(), nullptr);
        int ok = EC_POINT_set_compressed_coordinates(group, point, x, 0, ctx);
        BN_free(x);
        if (ok == 1 && EC_POINT_is_on_curve(group, point, ctx) == 1 && !EC_POINT_is_at_infinity(group, point)) {
            return point;
        }
    }
    EC_POINT_free(point);
    return nullptr;
}

static QByteArray pointBytes(const EC_GROUP* group, const EC_POINT* point, BN_CTX* ctx)
{
    QByteArray bytes(65, 0);
    size_t size = EC_POINT_point2oct(group, point, POINT_CONVERSION_UNCOMPRESSED,
                                     (unsigned char*)bytes.data(), bytes.size(), ctx);
    bytes.resize((int)size);
    return bytes;
}

static QByteArray lengthPrefixed(const QByteArray& data)
{
    QByteArray size(4, 0);
    quint32 length = (quint32)data.size();
    size[0] = (char)(length >> 24);
    size[1] = (char)(length >> 16);
    size[2] = (char)(length >> 8);
    size[3] = (char)length;
    return size + data;
}

// OpenSSL keeps the errors of a thread in a queue, and the TLS sockets of
// that thread take whatever is left there for their own failure. Nothing of
// ours may stay in it: a point that isn't on the curve is an ordinary answer here.
struct ErrorQueueGuard
{
    ErrorQueueGuard() { ERR_set_mark(); }
    ~ErrorQueueGuard() { ERR_pop_to_mark(); }
};

Pake::Pake(bool server)
    : d(new Data)
{
    ErrorQueueGuard guard;
    d->server = server;
    d->group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    d->ctx = BN_CTX_new();
    d->order = BN_new();
    d->scalar = BN_new();
    d->w = BN_new();
    if (d->group != nullptr) {
        EC_GROUP_get_order(d->group, d->order, d->ctx);
        d->m = fixedPoint(d->group, d->ctx, "BoxoLight SPAKE2 M ");
        d->n = fixedPoint(d->group, d->ctx, "BoxoLight SPAKE2 N ");
    }
}

Pake::~Pake()
{
    EC_POINT_free(d->m);
    EC_POINT_free(d->n);
    BN_clear_free(d->scalar);
    BN_clear_free(d->w);
    BN_free(d->order);
    BN_CTX_free(d->ctx);
    EC_GROUP_free(d->group);
    delete d;
}

QByteArray Pake::start(const QByteArray& secret)
{
    ErrorQueueGuard guard;
    if (d->group == nullptr || d->m == nullptr || d->n == nullptr) {
        return QByteArray();
    }

    // w = H(secret) mod order, never zero
    QByteArray hash = QCryptographicHash::hash("BoxoLight SPAKE2 w " + secret, QCryptographicHash::Sha512);
    BIGNUM* wide = BN_bin2bn((const unsigned char*)hash.constData(), hash.size(), nullptr);
    BN_nnmod(d->w, wide, d->order, d->ctx);
    BN_clear_free(wide);
    if (BN_is_zero(d->w)) {
        BN_one(d->w);
    }

    do {
        if (BN_rand_range(d->scalar, d->order) != 1) {
            return QByteArray();
        }
    } while (BN_is_zero(d->scalar));

    // T = scalar*G + w*(M or N)
    EC_POINT* message = EC_POINT_new(d->group);
    int ok = EC_POINT_mul(d->group, message, d->scalar, d->server ? d->n : d->m, d->w, d->ctx);
    if (ok == 1) {
        d->ours = pointBytes(d->group, message, d->ctx);
    }
    EC_POINT_free(message);
    return ok == 1 ? d->ours : QByteArray();
}

bool Pake::finish(const QByteArray& peerMessage, const QByteArray& context)
{
    ErrorQueueGuard guard;
    if (d->ours.isEmpty() || peerMessage.size() != 65) {
        return false;
    }

    bool done = false;
    EC_POINT* peer = EC_POINT_new(d->group);
    EC_POINT* blind = EC_POINT_new(d->group);
    EC_POINT* shared = EC_POINT_new(d->group);

    if (EC_POINT_oct2point(d->group, peer, (const unsigned char*)peerMessage.constData(),
                           peerMessage.size(), d->ctx) == 1 &&
            EC_POINT_is_on_curve(d->group, peer, d->ctx) == 1 &&
            !EC_POINT_is_at_infinity(d->group, peer) &&
            // K = scalar * (peer - w*(their blinding point))
            EC_POINT_mul(d->group, blind, nullptr, d->server ? d->m : d->n, d->w, d->ctx) == 1 &&
            EC_POINT_invert(d->group, blind, d->ctx) == 1 &&
            EC_POINT_add(d->group, shared, peer, blind, d->ctx) == 1 &&
            EC_POINT_mul(d->group, shared, nullptr, shared, d->scalar, d->ctx) == 1 &&
            !EC_POINT_is_at_infinity(d->group, shared)) {
        QByteArray wBytes(BN_num_bytes(d->w), 0);
        BN_bn2bin(d->w, (unsigned char*)wBytes.data());

        const QByteArray& clientMessage = d->server ? peerMessage : d->ours;
        const QByteArray& serverMessage = d->server ? d->ours : peerMessage;

        QCryptographicHash hash(QCryptographicHash::Sha256);
        hash.addData(lengthPrefixed(context));
        hash.addData(lengthPrefixed(clientMessage));
        hash.addData(lengthPrefixed(serverMessage));
        hash.addData(lengthPrefixed(pointBytes(d->group, shared, d->ctx)));
        hash.addData(lengthPrefixed(wBytes));
        d->key = hash.result();
        done = true;
    }

    EC_POINT_clear_free(shared);
    EC_POINT_clear_free(blind);
    EC_POINT_free(peer);
    return done;
}

QByteArray Pake::confirmation(bool ofServer) const
{
    if (d->key.isEmpty()) {
        return QByteArray();
    }
    return QMessageAuthenticationCode::hash(ofServer ? "BoxoLight server knows" : "BoxoLight client knows",
                                            d->key, QCryptographicHash::Sha256);
}

}
