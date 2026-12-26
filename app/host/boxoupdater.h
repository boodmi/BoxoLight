#pragma once

#include <QObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUrl>

class QNetworkReply;
class QFile;

// BoxoLight: looks for a newer release, downloads its installer (the .exe on
// Windows, the .deb on Linux) and runs it. The program is started again by
// the installer on Windows and by us on Linux.
class BoxoUpdater : public QObject
{
    Q_OBJECT

public:
    enum State {
        Idle,
        Checking,
        UpToDate,
        Available,
        Downloading,
        Installing,
        Failed,
    };
    Q_ENUM(State)

    explicit BoxoUpdater(QObject* parent = nullptr);

    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY changed)
    Q_PROPERTY(QString notes READ notes NOTIFY changed)
    Q_PROPERTY(QString errorText READ errorText NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY changed)
    Q_PROPERTY(bool autoCheck READ autoCheck WRITE setAutoCheck NOTIFY autoCheckChanged)

    State state() const { return m_State; }
    static QString currentVersion();
    QString latestVersion() const { return m_LatestVersion; }
    QString notes() const { return m_Notes; }
    QString errorText() const { return m_ErrorText; }
    double progress() const { return m_Progress; }
    bool autoCheck() const;
    void setAutoCheck(bool enabled);

    // A manual check reports failures, an automatic one stays quiet
    Q_INVOKABLE void check(bool manual = true);
    Q_INVOKABLE void install();

    // Call once after the window is up
    void startAutoCheck();

    // True once after the program came back from an update that interrupted
    // the host mode
    static bool takeRestartHostFlag();

signals:
    void changed();
    void autoCheckChanged();
    // Linux: the new version is installed, the window should go away so the
    // new one can come up
    void restartRequested();

private:
    void setState(State state, const QString& error = QString());
    void onCheckFinished(QNetworkReply* reply, bool manual);
    void onDownloadFinished(QNetworkReply* reply);
    void runInstaller(const QString& path);

    State m_State = Idle;
    QString m_LatestVersion;
    QString m_Notes;
    QString m_ErrorText;
    QUrl m_AssetUrl;
    QString m_AssetName;
    double m_Progress = 0;
    QNetworkAccessManager m_Nam;
    QFile* m_File = nullptr;
    QTimer m_Timer;
};
