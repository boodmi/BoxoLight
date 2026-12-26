#pragma once

#include <QObject>
#include <QLocalServer>

class BoxoTray;

// BoxoLight: what the main window needs from the desktop around it. One
// running window per user, what closing the window does, and the tray icon
// the window hides behind.
class BoxoShell : public QObject
{
    Q_OBJECT

public:
    explicit BoxoShell(QObject* parent = nullptr);

    // "ask" until the user has chosen, then "tray" or "quit"
    Q_PROPERTY(QString closeAction READ closeAction WRITE setCloseAction NOTIFY closeActionChanged)
    Q_PROPERTY(bool trayAvailable READ trayAvailable CONSTANT)
    // The program is on its way out (not just the window being closed)
    Q_PROPERTY(bool quitting READ quitting NOTIFY quittingChanged)
    // This process shows one connection (started by the main window) and
    // goes away with it
    Q_PROPERTY(bool sessionMode READ sessionMode CONSTANT)

    QString closeAction() const;
    void setCloseAction(QString action);
    bool trayAvailable() const;
    bool quitting() const { return m_Quitting; }
    static bool sessionMode();

    // Connects to the address in a process of its own, so this window stays
    // usable meanwhile. delayMs lets a session that is being replaced end first.
    Q_INVOKABLE static bool startSession(QString address, int delayMs = 0);

    // Brings the main window forward (starts it if needed)
    Q_INVOKABLE static void showMainWindow();

    // A window of a connection tells the main window how it is doing
    // ("started", "shown"): the main window waits for that
    Q_INVOKABLE static void notifyMain(QString what);

    // The window is gone from the screen but the program stays: show the icon
    Q_INVOKABLE void hideToTray();
    Q_INVOKABLE void windowShown();

    // If a window of ours is already running, tells it to come forward (and
    // to connect to the address, if any) and returns true. Otherwise starts
    // listening for such requests.
    bool handOverToRunningInstance(const QString& address);

signals:
    void closeActionChanged();
    void quittingChanged();
    void showRequested(QString address);
    void quitRequested();
    void sessionNotice(QString what);

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    static QString serverName();

    bool m_Quitting = false;

    QLocalServer m_Server;
    BoxoTray* m_Tray;
};
