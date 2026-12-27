#include "boxoupdater.h"
#include "backend/boxolang.h"
#include "hostconfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

#define SER_UPDATECHECK "updatecheck"
#define SER_RESTARTHOST "restarthostafterupdate"

// Where the releases are looked up. Must answer like GitHub's
// "releases/latest" API: tag_name, body and assets[] with name and
// browser_download_url.
#define DEFAULT_RELEASES_URL "https://api.github.com/repos/boodmi/BoxoLight/releases/latest"

// "v1.2.3" -> 1002003; 0 if it isn't a version
static int versionNumber(const QString& version)
{
    QRegularExpressionMatch match = QRegularExpression("^v?(\\d+)\\.(\\d+)(?:\\.(\\d+))?").match(version.trimmed());
    if (!match.hasMatch()) {
        return 0;
    }
    return match.captured(1).toInt() * 1000000 + match.captured(2).toInt() * 1000 + match.captured(3).toInt();
}

BoxoUpdater::BoxoUpdater(QObject* parent)
    : QObject(parent)
{
    connect(&m_Timer, &QTimer::timeout, this, [this]() {
        if (autoCheck() && (m_State == Idle || m_State == UpToDate || m_State == Failed)) {
            check(false);
        }
    });
}

QString BoxoUpdater::currentVersion()
{
    return QString(VERSION_STR);
}

bool BoxoUpdater::autoCheck() const
{
    return QSettings().value(SER_UPDATECHECK, true).toBool();
}

void BoxoUpdater::setAutoCheck(bool enabled)
{
    if (enabled != autoCheck()) {
        QSettings().setValue(SER_UPDATECHECK, enabled);
        emit autoCheckChanged();
    }
}

bool BoxoUpdater::takeRestartHostFlag()
{
    QSettings settings;
    bool result = settings.value(SER_RESTARTHOST, false).toBool();
    if (result) {
        settings.remove(SER_RESTARTHOST);
    }
    return result;
}

void BoxoUpdater::startAutoCheck()
{
    m_Timer.start(6 * 60 * 60 * 1000);
    if (autoCheck()) {
        QTimer::singleShot(4000, this, [this]() {
            if (m_State == Idle) {
                check(false);
            }
        });
    }
}

void BoxoUpdater::setState(State state, const QString& error)
{
    m_State = state;
    m_ErrorText = error;
    if (!error.isEmpty()) {
        qWarning() << "Updater:" << error;
    }
    emit changed();
}

void BoxoUpdater::check(bool manual)
{
    if (m_State == Checking || m_State == Downloading || m_State == Installing) {
        return;
    }

    QString url = qEnvironmentVariable("BOXOLIGHT_UPDATE_URL");
    if (url.isEmpty()) {
        url = QSettings().value("updateurl", DEFAULT_RELEASES_URL).toString();
    }

    QNetworkRequest request{QUrl(url)};
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("User-Agent", "BoxoLight-updater");
    request.setTransferTimeout(15000);

    // An automatic check must not wipe an offer that is already on screen
    if (manual || m_State != Available) {
        setState(Checking);
    }

    QNetworkReply* reply = m_Nam.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, manual]() {
        onCheckFinished(reply, manual);
    });
}

void BoxoUpdater::onCheckFinished(QNetworkReply* reply, bool manual)
{
    reply->deleteLater();

    bool hadOffer = m_State == Available;
    auto failed = [&](const QString& text) {
        if (hadOffer) {
            return;
        }
        if (manual) {
            setState(Failed, text);
        }
        else {
            qInfo() << "Updater: automatic check failed:" << text;
            setState(Idle);
        }
    };

    int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        failed(status == 404 ? QString(Tr("The list of versions is not available (reply 404)."))
                             : QString(Tr("Could not check for updates: %1")).arg(reply->errorString()));
        return;
    }

    QJsonObject release = QJsonDocument::fromJson(reply->readAll()).object();
    QString tag = release.value("tag_name").toString();
    int revision = versionNumber(tag);
    if (revision == 0) {
        failed(Tr("Could not read the reply of the update server."));
        return;
    }

#if defined(Q_OS_WIN32)
    const QString suffix = "Setup-x64.exe";
#elif defined(Q_OS_DARWIN)
    const QString suffix = "macOS.dmg";
#else
    const QString suffix = "_amd64.deb";
#endif

    QUrl assetUrl;
    QString assetName;
    const QJsonArray assets = release.value("assets").toArray();
    for (const QJsonValue& value : assets) {
        QJsonObject asset = value.toObject();
        if (asset.value("name").toString().endsWith(suffix)) {
            assetName = asset.value("name").toString();
            assetUrl = QUrl(asset.value("browser_download_url").toString());
            break;
        }
    }

    qInfo() << "Updater: latest release" << tag << "ours" << currentVersion() << assetUrl;

    if (revision <= versionNumber(currentVersion()) || !assetUrl.isValid() || assetUrl.isEmpty()) {
        m_LatestVersion.clear();
        setState(UpToDate);
        return;
    }

    m_LatestVersion = tag.startsWith('v') ? tag.mid(1) : tag;
    m_Notes = release.value("body").toString().trimmed();
    m_AssetUrl = assetUrl;
    m_AssetName = assetName.section('/', -1).section('\\', -1);
    setState(Available);

    if (!qEnvironmentVariableIsEmpty("BOXOLIGHT_UPDATE_TEST")) {
        install();
    }
}

void BoxoUpdater::install()
{
    if (m_State != Available && m_State != Failed) {
        return;
    }
    if (!m_AssetUrl.isValid() || m_AssetName.isEmpty()) {
        check(true);
        return;
    }

    QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + "/BoxoLight-update";
    QDir(dir).removeRecursively();
    QDir().mkpath(dir);

    m_File = new QFile(dir + "/" + m_AssetName, this);
    if (!m_File->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        delete m_File;
        m_File = nullptr;
        setState(Failed, Tr("Could not create a file to download the update into."));
        return;
    }

    m_Progress = 0;
    setState(Downloading);

    QNetworkRequest request(m_AssetUrl);
    request.setRawHeader("User-Agent", "BoxoLight-updater");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    // Half a minute of silence means the download is stuck
    request.setTransferTimeout(30000);

    QNetworkReply* reply = m_Nam.get(request);
    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (m_File != nullptr) {
            m_File->write(reply->readAll());
        }
    });
    connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        double progress = total > 0 ? (double)received / total : 0;
        if (progress - m_Progress >= 0.01 || progress >= 1.0) {
            m_Progress = progress;
            emit changed();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        onDownloadFinished(reply);
    });
}

void BoxoUpdater::onDownloadFinished(QNetworkReply* reply)
{
    reply->deleteLater();

    QString path;
    if (m_File != nullptr) {
        m_File->write(reply->readAll());
        path = m_File->fileName();
        m_File->close();
        delete m_File;
        m_File = nullptr;
    }

    if (reply->error() != QNetworkReply::NoError || path.isEmpty() || QFileInfo(path).size() < 1024 * 1024) {
        setState(Failed, QString(Tr("Could not download the update: %1")).arg(reply->errorString()));
        return;
    }

    runInstaller(path);
}

void BoxoUpdater::runInstaller(const QString& path)
{
    setState(Installing);

    // Test hook: everything but the installation itself
    if (!qEnvironmentVariableIsEmpty("BOXOLIGHT_UPDATE_TEST")) {
        setState(Failed, "test: downloaded " + path + " " + QString::number(QFileInfo(path).size()));
        return;
    }

    // The installer stops the background process; it is started again by the
    // new version when its window comes up
    if (!HostConfig::agentCommand("status").isEmpty()) {
        QSettings().setValue(SER_RESTARTHOST, true);
    }

#if defined(Q_OS_WIN32)
    // Silent: asks for administrator rights, replaces the files, starts the program.
    // The new version goes where this one runs from, not where the installer
    // would put it by default. /D= has to be the last thing on the command
    // line and takes no quotes, spaces in the path included.
    QProcess installer;
    installer.setProgram(QDir::toNativeSeparators(path));
    installer.setNativeArguments("/S /D=" + QDir::toNativeSeparators(QCoreApplication::applicationDirPath()));
    if (!installer.startDetached()) {
        QSettings().remove(SER_RESTARTHOST);
        setState(Failed, Tr("Could not start the installer. The file is here: %1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    // The installer closes us. If we are still here, it didn't work out.
    QTimer::singleShot(120000, this, [this, path]() {
        if (m_State == Installing) {
            QSettings().remove(SER_RESTARTHOST);
            setState(Failed, Tr("The installer did not finish. Run it yourself: %1").arg(QDir::toNativeSeparators(path)));
        }
    });
#elif defined(Q_OS_DARWIN)
    // The disk image opens in Finder; the new version is dragged over the old one
    QSettings().remove(SER_RESTARTHOST);
    if (QProcess::startDetached("/usr/bin/open", QStringList() << path)) {
        setState(Failed, Tr("The update is downloaded and opened. Quit BoxoLight and drag the new version to Applications."));
    }
    else {
        setState(Failed, Tr("The update is downloaded: %1").arg(path));
    }
#else
    QString pkexec = QStandardPaths::findExecutable("pkexec");
    if (pkexec.isEmpty()) {
        QSettings().remove(SER_RESTARTHOST);
        setState(Failed, Tr("The update is downloaded: %1. Install it with: sudo apt install %1").arg(path));
        return;
    }

    QProcess* process = new QProcess(this);
    connect(process, &QProcess::finished, this, [this, process, path](int exitCode, QProcess::ExitStatus) {
        QByteArray output = process->readAll();
        process->deleteLater();

        if (exitCode != 0) {
            QSettings().remove(SER_RESTARTHOST);
            qWarning() << "Updater: installer output:" << output.right(2000);
            setState(Failed, exitCode == 126 || exitCode == 127 ?
                         QString(Tr("The installation was cancelled: no password was entered.")) :
                         QString(Tr("The installation failed (code %1). You can do it yourself: sudo apt install %2")).arg(exitCode).arg(path));
            return;
        }

        // The old background process still runs the old code
        HostConfig::agentCommand("quit", 3000);

        QProcess::startDetached("/bin/sh", QStringList() << "-c"
                                << "sleep 2; exec \"$0\"" << QCoreApplication::applicationFilePath());
        emit restartRequested();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            QSettings().remove(SER_RESTARTHOST);
            setState(Failed, Tr("Could not start the installation of the update."));
        }
    });
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->start(pkexec, QStringList() << "env" << "DEBIAN_FRONTEND=noninteractive"
                                         << "apt-get" << "install" << "-y" << path);
#endif
}
