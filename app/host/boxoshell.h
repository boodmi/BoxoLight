#pragma once

#include <QObject>
#include <QLocalServer>

class BoxoTray;
class QThread;

// BoxoLight: what the main window needs from the desktop around it. One
// running window per user, what closing the window does, and the tray icon
// the window hides behind.
class BoxoShell : public QObject
{
    Q_OBJECT

public:
    explicit BoxoShell(QObject* parent = nullptr);
    ~BoxoShell();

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

    // Main window: the name startSession gave to the window it has just
    // started, which that window signs its notices with. Empty when this
    // window cannot hear from it - then it is on its own, as it used to be.
    static QString startedSessionId();
    // Window of a connection: the name it was given. Empty if it was started
    // by hand or by a main window that does not listen to it.
    static QString sessionId();

    // Brings the main window forward (starts it if needed)
    Q_INVOKABLE static void showMainWindow();

    // A window of a connection tells the main window how it is doing:
    // "alive" (every few seconds, by itself), "launching", "started", "shown",
    // "failed" with the text of the error, "handback". True if the main
    // window has heard it and knows this window - then what was told is the
    // main window's business now. False: nobody there, so this window has to
    // speak for itself.
    Q_INVOKABLE static bool notifyMain(QString what, QString text = QString());
    // Window of a connection: the main window has answered that it does not
    // wait for this connection any more (Cancel was pressed there)
    Q_INVOKABLE static bool stopAsked();
    // Main window, while sessionNotice is being handled: what to answer to
    // that window - "ok", "stop" or "unknown"
    Q_INVOKABLE void answerNotice(QString answer);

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
    // Main window: id is empty for a window of a version before 1.7.2
    void sessionNotice(QString id, QString what, QString text);
    // Window of a connection: see stopAsked()
    void stopRequested();

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    static QString serverName();

    bool m_Quitting = false;

    QLocalServer m_Server;
    BoxoTray* m_Tray;
    QString m_NoticeAnswer;
    QThread* m_Beat = nullptr;
};
