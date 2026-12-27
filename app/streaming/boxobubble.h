#pragma once

#include "SDL_compat.h"
#include "video/overlaymanager.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QRect>
#include <QString>
#include <QVector>

class SdlInputHandler;
class StreamingPreferences;
class ClipLink;

// BoxoLight: the "remote" ("Пульт") - a draggable round button drawn on top
// of the stream which opens a menu for controlling the session without
// remembering key combos. It also draws short messages and the progress of
// file transfers at the bottom of the picture.
//
// It is drawn through the regular overlay path of the active video renderer,
// so it works the same way in windowed, borderless and exclusive full-screen.
// All methods must be called on the thread running the SDL event loop.
class BoxoBubble
{
    Q_DECLARE_TR_FUNCTIONS(BoxoBubble)

public:
    // clip may be null (no channel to the host). reconnectAddress is what a
    // new connection to the same host is started with (changing the quality
    // needs one); empty if that isn't possible.
    BoxoBubble(SDL_Window* window, SdlInputHandler* input, Overlay::OverlayManager* overlayManager,
               StreamingPreferences* preferences, ClipLink* clip, const QString& reconnectAddress);
    ~BoxoBubble();

    // Redraws everything. Must be called after the renderer is (re)created
    // and after the window changes size.
    void refresh();

    // These return true if the event was consumed and must not reach the host
    bool handleMouseButtonEvent(SDL_MouseButtonEvent* event);
    bool handleMouseMotionEvent(SDL_MouseMotionEvent* event);
    bool handleKeyEvent(SDL_KeyboardEvent* event);

    void notifyMouseLeave();
    void closeMenu();

    // A short message at the bottom of the picture
    void showToast(const QString& text, int durationMs = 4000);

    // Call a few times a second: messages expire, transfers move on
    void tick();

private:
    enum Action {
        ActionFullScreen,
        ActionMonitorPage,
        ActionQualityPage,
        ActionResolutionPage,
        ActionSystemKeys,
        ActionGameMouse,
        ActionStats,
        ActionPasteText,
        ActionCtrlAltDel,
        ActionLock,
        ActionPin,
        ActionHide,
        ActionMainWindow,
        ActionMinimize,
        ActionDisconnect,
        ActionBack,
        ActionMonitor,   // + value
        ActionQuality,   // + value
        ActionResolution, // + value
        ActionPrivacy,
    };

    enum Page {
        PageMain,
        PageMonitor,
        PageQuality,
        PageResolution,
    };

    struct MenuItem {
        Action action;
        int value;
        QString text;
        QString hint;
        bool checkable;
        bool checked;
        bool separatorBefore;
        bool destructive;
        bool keepOpen;
        QRect rect; // Relative to the menu panel
    };

    bool isUsable() const;
    void updateGeometry();
    void buildMenu();
    void layoutMenu();
    void clampPosition();
    QPoint toPixels(int windowX, int windowY) const;
    bool hitBubble(const QPoint& p) const;
    QRectF logoArea() const;
    int hitMenuItem(const QPoint& p) const;
    void perform(const MenuItem& item);
    void render();
    void savePosition();
    void setButtonVisible(bool visible);
    void sendHostKeys(const QVector<short>& keys);
    void addItem(Action action, const QString& text, const QString& hint = QString(),
                 bool checkable = false, bool checked = false);

    SDL_Window* m_Window;
    SdlInputHandler* m_Input;
    Overlay::OverlayManager* m_OverlayManager;
    StreamingPreferences* m_Preferences;
    ClipLink* m_Clip;
    QString m_ReconnectAddress;
    QImage m_Logo;
    QImage m_LogoScaled;

    int m_ViewWidth;
    int m_ViewHeight;
    int m_Base;      // Size everything is derived from, before the user's scale
    int m_Diameter;

    // Position of the bubble as a fraction of the free space, so it
    // survives window resizes and full-screen toggles.
    double m_FracX;
    double m_FracY;
    QPoint m_Pos; // Top-left of the bubble in drawable pixels

    bool m_ButtonVisible;
    bool m_Pinned;
    bool m_Hovered;
    bool m_Pressed;
    bool m_Dragging;
    bool m_SwallowRelease;
    QPoint m_PressPoint;
    QPoint m_GrabOffset;

    bool m_MenuOpen;
    Page m_Page;
    QVector<MenuItem> m_Items;
    QRect m_MenuRect; // In drawable pixels
    int m_HoveredItem;
    int m_PressedItem;

    // The strip at the bottom
    QString m_Toast;
    QElapsedTimer m_ToastTimer;
    int m_ToastDuration;
    bool m_TransferActive;
    QString m_TransferText;
    double m_TransferFraction;
};
