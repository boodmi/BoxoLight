#include "curtain.h"
#include "hostconfig.h"
#include "backend/boxolang.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QOperatingSystemVersion>
#include <QPainter>
#include <QRasterWindow>
#include <QScreen>
#include <QTimer>
#include <QVector>

#ifdef Q_OS_WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#endif

#define ESCAPE_HOLD_MS 5000

bool Curtain::supported()
{
#ifdef Q_OS_WIN32
    // Windows that a capture does not see came with Windows 10 version 2004
    return QOperatingSystemVersion::current() >=
            QOperatingSystemVersion(QOperatingSystemVersion::Windows, 10, 0, 19041);
#else
    return false;
#endif
}

QImage Curtain::picture(QSize pixels, const QString& who)
{
    QImage image(pixels, QImage::Format_RGB32);
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);

    QLinearGradient background(0, 0, 0, pixels.height());
    background.setColorAt(0, QColor("#0B1420"));
    background.setColorAt(1, QColor("#070C14"));
    painter.fillRect(image.rect(), background);

    // Everything is sized from the screen, so it looks the same on any monitor
    double unit = qMin(pixels.width(), pixels.height()) / 100.0;
    double centerX = pixels.width() / 2.0;
    double y = pixels.height() * 0.30;

    QImage logo(":/res/boxolith.png");
    if (!logo.isNull()) {
        double logoHeight = unit * 14;
        double logoWidth = logoHeight * logo.width() / logo.height();
        painter.drawImage(QRectF(centerX - logoWidth / 2, y, logoWidth, logoHeight), logo);
        y += logoHeight + unit * 5;
    }

    auto line = [&](const QString& text, double size, bool bold, const QColor& color, double gap) {
        QFont font = painter.font();
        font.setPixelSize(qMax(10, (int)(unit * size)));
        font.setBold(bold);
        painter.setFont(font);
        painter.setPen(color);
        QRectF box(pixels.width() * 0.1, y, pixels.width() * 0.8, unit * size * 4);
        QRectF used;
        painter.drawText(box, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, text, &used);
        y += used.height() + unit * gap;
    };

    line(Tr("This computer is being controlled through BoxoLight"), 3.6, true, QColor("#EAF4FC"), 2.2);
    line(who.isEmpty() ? Tr("The one who is connected has hidden the screen.")
                       : Tr("%1 is connected and has hidden the screen.").arg(who),
         2.2, false, QColor("#9FB4C8"), 5);
    line(Tr("To take the control back, hold Esc for 5 seconds"), 1.9, false, QColor("#5E7389"), 0);

    return image;
}

namespace {

class CurtainWindow : public QRasterWindow
{
public:
    CurtainWindow(QScreen* screen, const QString& who)
        : m_Who(who)
    {
        setFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                 Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
        setScreen(screen);
        setGeometry(screen->geometry());
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QSize pixels = size() * devicePixelRatio();
        if (m_Picture.size() != pixels) {
            m_Picture = Curtain::picture(pixels, m_Who);
        }
        QPainter painter(this);
        painter.drawImage(QRect(QPoint(0, 0), size()), m_Picture);
    }

private:
    QString m_Who;
    QImage m_Picture;
};

#ifdef Q_OS_WIN32
ULONGLONG s_EscapeDownSince = 0;

// What the engine sends for the one who is connected is marked as injected;
// what comes from the keyboard and the mouse of this computer is not, and is
// swallowed.
LRESULT CALLBACK keyboardHook(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT* key = (const KBDLLHOOKSTRUCT*)lParam;
        if (!(key->flags & LLKHF_INJECTED)) {
            if (key->vkCode == VK_ESCAPE) {
                if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                    ULONGLONG now = GetTickCount64();
                    if (s_EscapeDownSince == 0) {
                        s_EscapeDownSince = now;
                    }
                    else if (now - s_EscapeDownSince >= ESCAPE_HOLD_MS) {
                        // The person at the computer wants it back
                        QMetaObject::invokeMethod(qApp, "quit", Qt::QueuedConnection);
                    }
                }
                else {
                    s_EscapeDownSince = 0;
                }
            }
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT CALLBACK mouseHook(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION) {
        const MSLLHOOKSTRUCT* mouse = (const MSLLHOOKSTRUCT*)lParam;
        if (!(mouse->flags & LLMHF_INJECTED)) {
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}
#endif

}

int Curtain::run(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    BoxoLang::apply();

    // --host-curtain [who]
    QString who = app.arguments().value(2);

    // For the tests: only the picture
    QString shot = qEnvironmentVariable("BOXOLIGHT_UI_SHOT");
    if (!shot.isEmpty()) {
        return picture(QSize(1600, 900), who).save(shot) ? 0 : 1;
    }

    if (!supported()) {
        return 3;
    }

#ifdef Q_OS_WIN32
    QVector<CurtainWindow*> windows;
    const auto screens = QGuiApplication::screens();
    for (QScreen* screen : screens) {
        CurtainWindow* window = new CurtainWindow(screen, who);
        // Before it is shown: a window that got into the picture even for a
        // moment would be what the one who is connected sees
        if (!SetWindowDisplayAffinity((HWND)window->winId(), WDA_EXCLUDEFROMCAPTURE)) {
            qWarning() << "Curtain: the window cannot be left out of the capture:" << GetLastError();
            return 3;
        }
        windows.append(window);
    }
    for (CurtainWindow* window : std::as_const(windows)) {
        window->show();
    }

    HHOOK keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook, GetModuleHandleW(nullptr), 0);
    HHOOK mouse = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, GetModuleHandleW(nullptr), 0);
    if (keyboard == nullptr || mouse == nullptr) {
        qWarning() << "Curtain: the keyboard and the mouse stay with the person at the computer:" << GetLastError();
    }

    QTimer keeper;
    int unanswered = 0;
    QObject::connect(&keeper, &QTimer::timeout, &app, [&]() {
        // Menus and other "always on top" windows must not come over it
        for (CurtainWindow* window : std::as_const(windows)) {
            SetWindowPos((HWND)window->winId(), HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        // Nobody to take it away any more: the computer goes back to its owner
        if (HostConfig::agentCommand("privacy", 150).trimmed() == "on") {
            unanswered = 0;
        }
        else if (++unanswered >= 3) {
            app.quit();
        }
    });
    keeper.start(1500);

    // A screen that is plugged in later is not covered: better to end than to leave it open
    QObject::connect(&app, &QGuiApplication::screenAdded, &app, &QCoreApplication::quit);

    int result = app.exec();

    if (keyboard != nullptr) {
        UnhookWindowsHookEx(keyboard);
    }
    if (mouse != nullptr) {
        UnhookWindowsHookEx(mouse);
    }
    qDeleteAll(windows);
    return result;
#else
    return 3;
#endif
}
