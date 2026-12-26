#include "hostconfig.h"

#include <QDateTime>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QNetworkInterface>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTcpSocket>

#include <algorithm>

#define DEFAULT_BASE_PORT 47989

namespace HostConfig
{

static QString randomString(int length)
{
    static const char k_Alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    QString result;
    for (int i = 0; i < length; i++) {
        result.append(QLatin1Char(k_Alphabet[QRandomGenerator::system()->bounded((int)sizeof(k_Alphabet) - 1)]));
    }
    return result;
}

static QJsonObject readJson(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject();
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

static bool writePrivateFile(const QString& path, const QByteArray& data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(data);
    return true;
}

#ifdef Q_OS_WIN32
static bool isAscii(const QString& text)
{
    for (QChar c : text) {
        if (c.unicode() > 126) {
            return false;
        }
    }
    return true;
}

// The host engine can't open paths with characters outside of ASCII (a user
// called "Иван" has them in the profile directory). Such users get a
// directory under ProgramData instead, closed for everybody else.
static QString asciiHostDir(const QString& preferred)
{
    if (isAscii(preferred)) {
        return preferred;
    }

    QString base = qEnvironmentVariable("ProgramData");
    if (base.isEmpty() || !isAscii(base)) {
        base = "C:/ProgramData";
    }

    QString user = qEnvironmentVariable("USERDOMAIN") + "\\" + qEnvironmentVariable("USERNAME");
    QString tag = QCryptographicHash::hash(user.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    QString dir = QDir::fromNativeSeparators(base) + "/BoxoLight/host-" + tag;

    if (!QFileInfo::exists(dir)) {
        QDir().mkpath(dir);
        QString userName = qEnvironmentVariable("USERNAME");
        if (!userName.isEmpty()) {
            QProcess::execute("icacls", QStringList() << QDir::toNativeSeparators(dir)
                                                      << "/inheritance:r"
                                                      << "/grant:r" << userName + ":(OI)(CI)F"
                                                      << "/grant:r" << "*S-1-5-18:(OI)(CI)F"
                                                      << "/grant:r" << "*S-1-5-32-544:(OI)(CI)F");
        }
    }
    return dir;
}
#endif

QString hostDir()
{
    static QString s_Dir;
    if (!s_Dir.isEmpty()) {
        return s_Dir;
    }

    QString dir = qEnvironmentVariable("BOXOLIGHT_HOST_DIR");
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/host";
    }
#ifdef Q_OS_WIN32
    dir = asciiHostDir(QDir(dir).absolutePath());
#endif
    QDir().mkpath(dir);
    s_Dir = QDir(dir).absolutePath();
    return s_Dir;
}

int basePort()
{
    bool ok;
    int port = qEnvironmentVariableIntValue("BOXOLIGHT_HOST_PORT", &ok);
    if (!ok || port < 1029 || port > 65000) {
        port = DEFAULT_BASE_PORT;
    }
    return port;
}

int webPort()
{
    return basePort() + 1;
}

int clipPortForHttpPort(int httpPort)
{
    return httpPort + 22;
}

int clipPort()
{
    return clipPortForHttpPort(basePort());
}

QString findSunshine()
{
    QStringList candidates;

    QString fromEnv = qEnvironmentVariable("BOXOLIGHT_SUNSHINE");
    if (!fromEnv.isEmpty()) {
        candidates << fromEnv;
    }

    QString appDir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN32
    candidates << appDir + "/sunshine/sunshine.exe"
               << appDir + "/Sunshine/sunshine.exe";
    for (const char* var : {"ProgramW6432", "ProgramFiles"}) {
        QString programFiles = qEnvironmentVariable(var);
        if (!programFiles.isEmpty()) {
            candidates << programFiles + "/Sunshine/sunshine.exe";
        }
    }
#else
    // The one that comes inside our package first
    candidates << appDir + "/sunshine/sunshine"
               << "/opt/boxolight/sunshine/sunshine";
    QString inPath = QStandardPaths::findExecutable("sunshine");
    if (!inPath.isEmpty()) {
        candidates << inPath;
    }
    candidates << "/usr/bin/sunshine"
               << "/usr/local/bin/sunshine";
#endif

    for (const QString& candidate : std::as_const(candidates)) {
        QFileInfo info(candidate);
        if (info.isFile()) {
            return info.absoluteFilePath();
        }
    }
    return QString();
}

QString bundledSunshinePackage()
{
#ifdef Q_OS_LINUX
    for (const QString& path : {QCoreApplication::applicationDirPath() + "/sunshine/sunshine.deb",
                                QStringLiteral("/opt/boxolight/sunshine/sunshine.deb")}) {
        if (QFileInfo::exists(path)) {
            return path;
        }
    }
#endif
    return QString();
}

QString controlName()
{
    QString name = "boxolight-agent";
    if (basePort() != DEFAULT_BASE_PORT) {
        name += "-" + QString::number(basePort());
    }
#ifndef Q_OS_WIN32
    // Keep users of the same machine apart
    name += "-" + QString::fromLocal8Bit(qgetenv("USER"));
#endif
    return name;
}

bool sunshineListening()
{
    QTcpSocket socket;
    socket.connectToHost(QHostAddress(QHostAddress::LocalHost), basePort());
    bool connected = socket.waitForConnected(300);
    socket.abort();
    return connected;
}

QJsonObject managedCredentials()
{
    return readJson(hostDir() + "/agent.json");
}

QString ensureManagedConfig()
{
    QString dir = hostDir();
    QString configPath = dir + "/sunshine.conf";
    QString statePath = dir + "/sunshine_state.json";

    QDir().mkpath(dir + "/credentials");

    if (!QFileInfo::exists(configPath)) {
        QString name = QSysInfo::machineHostName();
        if (name.isEmpty()) {
            name = "BoxoLight";
        }

        QString config;
        config += "sunshine_name = " + name + "\n";
        if (basePort() != DEFAULT_BASE_PORT) {
            config += "port = " + QString::number(basePort()) + "\n";
        }
        config += "file_state = " + statePath + "\n";
        config += "credentials_file = " + statePath + "\n";
        config += "pkey = " + dir + "/credentials/cakey.pem\n";
        config += "cert = " + dir + "/credentials/cacert.pem\n";
        config += "file_apps = " + dir + "/apps.json\n";
        config += "log_path = " + dir + "/sunshine.log\n";

        QFile file(configPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.write(config.toUtf8());
        }
    }

    // Sunshine is a part of BoxoLight here and shouldn't show up on its own:
    // no tray icon of its own. Older configurations get the line added.
    {
        QFile file(configPath);
        QByteArray config;
        if (file.open(QIODevice::ReadOnly)) {
            config = file.readAll();
            file.close();
        }
        if (!config.contains("system_tray")) {
            if (!config.isEmpty() && !config.endsWith('\n')) {
                config += "\n";
            }
            config += "system_tray = disabled\n";
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                file.write(config);
            }
        }
    }

    if (!QFileInfo::exists(dir + "/apps.json")) {
        // BoxoLight always opens the desktop, so that's the only entry
        QJsonObject desktop;
        desktop["name"] = "Desktop";
        desktop["image-path"] = "desktop.png";
        QJsonObject apps;
        apps["env"] = QJsonObject();
        apps["apps"] = QJsonArray { desktop };

        QFile file(dir + "/apps.json");
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.write(QJsonDocument(apps).toJson());
        }
    }

    // The web API needs a login. Nobody has to type this one: we make it up,
    // keep it next to the configuration and use it ourselves.
    QJsonObject credentials = managedCredentials();
    QJsonObject state = readJson(statePath);
    if (credentials["user"].toString().isEmpty() || credentials["pass"].toString().isEmpty() ||
            state["username"].toString() != credentials["user"].toString()) {
        credentials["user"] = "boxolight";
        credentials["pass"] = randomString(32);

        QString salt = randomString(16);
        QByteArray hash = QCryptographicHash::hash((credentials["pass"].toString() + salt).toUtf8(),
                                                   QCryptographicHash::Sha256);
        state["username"] = credentials["user"];
        state["salt"] = salt;
        // Sunshine writes the bytes of the hash last to first
        std::reverse(hash.begin(), hash.end());
        state["password"] = QString::fromLatin1(hash.toHex().toUpper());

        writePrivateFile(statePath, QJsonDocument(state).toJson());
        writePrivateFile(dir + "/agent.json", QJsonDocument(credentials).toJson());
    }

    return configPath;
}

QString externalSunshineDir()
{
    QString fromEnv = qEnvironmentVariable("BOXOLIGHT_SUNSHINE_DIR");
    if (!fromEnv.isEmpty()) {
        return fromEnv;
    }

#ifdef Q_OS_WIN32
    QString sunshine = findSunshine();
    if (sunshine.isEmpty()) {
        return QString();
    }
    return QFileInfo(sunshine).absolutePath() + "/config";
#else
    QString configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configHome.isEmpty()) {
        configHome = QDir::homePath() + "/.config";
    }
    return configHome + "/sunshine";
#endif
}

Identity identity(bool managed)
{
    Identity id;
    QString dir = managed ? hostDir() : externalSunshineDir();
    if (!dir.isEmpty()) {
        id.certPath = dir + "/credentials/cacert.pem";
        id.keyPath = dir + "/credentials/cakey.pem";
        id.statePath = dir + "/sunshine_state.json";
    }
    return id;
}

QByteArray agentCommand(const QByteArray& command, int timeoutMs)
{
    QLocalSocket socket;
    socket.connectToServer(controlName());
    if (!socket.waitForConnected(timeoutMs)) {
        return QByteArray();
    }

    socket.write(command + "\n");
    socket.flush();

    QByteArray reply;
    while (!reply.contains('\n')) {
        if (!socket.waitForReadyRead(timeoutMs)) {
            break;
        }
        reply += socket.readAll();
    }
    return reply.trimmed();
}

bool startAgent()
{
    return QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                   QStringList() << "--host-agent");
}

#ifdef Q_OS_WIN32
#define RUN_KEY "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE "BoxoLightHost"
#else
static QString autostartFile()
{
    QString configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configHome.isEmpty()) {
        configHome = QDir::homePath() + "/.config";
    }
    return configHome + "/autostart/boxolight-host.desktop";
}
#endif

bool autostartEnabled()
{
#ifdef Q_OS_WIN32
    return QSettings(RUN_KEY, QSettings::NativeFormat).contains(RUN_VALUE);
#else
    return QFileInfo::exists(autostartFile());
#endif
}

void setAutostartEnabled(bool enabled)
{
    QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
#ifdef Q_OS_WIN32
    QSettings run(RUN_KEY, QSettings::NativeFormat);
    if (enabled) {
        run.setValue(RUN_VALUE, "\"" + exe + "\" --host-agent");
    }
    else {
        run.remove(RUN_VALUE);
    }
#else
    QString path = autostartFile();
    if (enabled) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QString entry;
            entry += "[Desktop Entry]\n";
            entry += "Type=Application\n";
            entry += "Name=BoxoLight host\n";
            entry += "Comment=Accept BoxoLight connections to this computer\n";
            entry += "Exec=\"" + exe + "\" --host-agent\n";
            entry += "Icon=boxolight\n";
            entry += "X-GNOME-Autostart-enabled=true\n";
            entry += "NoDisplay=true\n";
            file.write(entry.toUtf8());
        }
    }
    else {
        QFile::remove(path);
    }
#endif
}

QList<LocalAddress> localAddresses()
{
    QList<LocalAddress> result;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface& iface : interfaces) {
        if (!(iface.flags() & QNetworkInterface::IsUp) ||
                !(iface.flags() & QNetworkInterface::IsRunning) ||
                (iface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }

        // Skip the bridges of containers and virtual machines: nobody can
        // reach this computer through those
        QString name = iface.name().toLower();
        QString title = iface.humanReadableName().toLower();
        if (name.startsWith("docker") || name.startsWith("br-") || name.startsWith("veth") ||
                name.startsWith("virbr") || name.startsWith("lxc") || name.startsWith("vmnet") ||
                title.contains("vethernet") || title.contains("virtualbox") || title.contains("vmware")) {
            continue;
        }

        bool vpn = iface.type() == QNetworkInterface::Ppp || iface.type() == QNetworkInterface::Virtual ||
                (iface.flags() & QNetworkInterface::IsPointToPoint);
        for (const char* hint : {"tailscale", "tun", "tap", "wg", "zt", "ppp", "vpn", "wireguard", "zerotier", "openvpn"}) {
            if (name.startsWith(hint) || title.contains(hint)) {
                vpn = true;
            }
        }

        const auto entries = iface.addressEntries();
        for (const QNetworkAddressEntry& entry : entries) {
            QHostAddress address = entry.ip();
            if (address.protocol() != QAbstractSocket::IPv4Protocol || address.isLinkLocal()) {
                continue;
            }

            bool known = false;
            for (const LocalAddress& existing : std::as_const(result)) {
                known = known || existing.address == address.toString();
            }
            if (known) {
                continue;
            }

            LocalAddress item;
            item.address = address.toString();
            // 100.64.0.0/10 is what Tailscale and carrier NATs hand out
            item.vpn = vpn || address.isInSubnet(QHostAddress("100.64.0.0"), 10);
            item.wireless = iface.type() == QNetworkInterface::Wifi;
            result.append(item);
        }
    }

    // The local network first: that's the address people need most often
    std::stable_sort(result.begin(), result.end(), [](const LocalAddress& a, const LocalAddress& b) {
        return !a.vpn && b.vpn;
    });
    return result;
}

void openMainWindow()
{
    // The agent may run on another Qt platform than the window should
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.remove("QT_QPA_PLATFORM");
    process.setProcessEnvironment(environment);
    process.setProgram(QCoreApplication::applicationFilePath());
    process.startDetached();
}

QString plainAddress(QString address)
{
    address = address.trimmed().toLower();
    if (address.startsWith("::ffff:")) {
        address = address.mid(7);
    }
    if (address.startsWith('[') && address.endsWith(']')) {
        address = address.mid(1, address.size() - 2);
    }
    return address;
}

void muteAddress(const QString& address, int seconds)
{
    QString path = hostDir() + "/muted.json";
    qint64 now = QDateTime::currentMSecsSinceEpoch();

    QJsonObject muted;
    const QJsonObject saved = readJson(path);
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        if ((qint64)it.value().toDouble() > now) {
            muted[it.key()] = it.value();
        }
    }
    muted[plainAddress(address)] = (double)(now + seconds * 1000LL);
    writePrivateFile(path, QJsonDocument(muted).toJson());
}

bool addressMuted(const QString& address)
{
    const QJsonObject muted = readJson(hostDir() + "/muted.json");
    return (qint64)muted.value(plainAddress(address)).toDouble() > QDateTime::currentMSecsSinceEpoch();
}

}
