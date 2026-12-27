#include "boxobubble.h"
#include "input/input.h"
#include "settings/streamingpreferences.h"
#include "host/clipsync.h"
#include "host/boxoshell.h"

#include <Limelight.h>

#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QtMath>

#include <string.h>
#include <utility>

#define SER_BUBBLE_X "boxobubblex"
#define SER_BUBBLE_Y "boxobubbley"
#define SER_BUBBLE_PINNED "boxobubblepinned"

#define HIDE_HINT "Ctrl+Alt+Shift+B"

// Colors taken from the Boxolith logo
static const QColor k_Navy(0x0B, 0x1B, 0x2E);
static const QColor k_Ice(0xDC, 0xE9, 0xF2);
static const QColor k_Accent(0x4F, 0xA3, 0xE3);
static const QColor k_Danger(0xFF, 0x6B, 0x6B);

BoxoBubble::BoxoBubble(SDL_Window* window, SdlInputHandler* input, Overlay::OverlayManager* overlayManager,
                       StreamingPreferences* preferences, ClipLink* clip, const QString& reconnectAddress)
    : m_Window(window),
      m_Input(input),
      m_OverlayManager(overlayManager),
      m_Preferences(preferences),
      m_Clip(clip),
      m_ReconnectAddress(reconnectAddress),
      m_Logo(":/res/boxolith.png"),
      m_ViewWidth(0),
      m_ViewHeight(0),
      m_Base(0),
      m_Diameter(0),
      m_ButtonVisible(preferences->showBubble),
      m_Pinned(false),
      m_Hovered(false),
      m_Pressed(false),
      m_Dragging(false),
      m_SwallowRelease(false),
      m_MenuOpen(false),
      m_Page(PageMain),
      m_HoveredItem(-1),
      m_PressedItem(-1),
      m_ToastDuration(0),
      m_TransferActive(false),
      m_TransferFraction(0)
{
    QSettings settings;
    m_Pinned = settings.value(SER_BUBBLE_PINNED, false).toBool();
    m_FracX = qBound(0.0, settings.value(SER_BUBBLE_X, 1.0).toDouble(), 1.0);
    m_FracY = qBound(0.0, settings.value(SER_BUBBLE_Y, 0.18).toDouble(), 1.0);
}

BoxoBubble::~BoxoBubble()
{
    m_OverlayManager->setOverlaySurface(Overlay::OverlayBubble, nullptr, 0, 0);
}

bool BoxoBubble::isUsable() const
{
    // In relative ("game") mouse mode there is no pointer to click with
    return m_ButtonVisible && !SDL_GetRelativeMouseMode() && m_Diameter > 0;
}

void BoxoBubble::updateGeometry()
{
    int w, h;

#if SDL_VERSION_ATLEAST(2, 26, 0)
    SDL_GetWindowSizeInPixels(m_Window, &w, &h);
#else
    SDL_GetWindowSize(m_Window, &w, &h);
#endif

    if (w <= 0 || h <= 0) {
        return;
    }

    m_ViewWidth = w;
    m_ViewHeight = h;
    m_Base = qBound(40, h / 17, 104);
    m_Diameter = qBound(24, m_Base * m_Preferences->bubbleSize / 100, qMax(24, qMin(w, h) / 3));

    int margin = m_Diameter / 4;
    m_Pos.setX(margin + qRound(m_FracX * qMax(0, w - m_Diameter - 2 * margin)));
    m_Pos.setY(margin + qRound(m_FracY * qMax(0, h - m_Diameter - 2 * margin)));
}

void BoxoBubble::clampPosition()
{
    int margin = m_Diameter / 4;
    int freeX = qMax(1, m_ViewWidth - m_Diameter - 2 * margin);
    int freeY = qMax(1, m_ViewHeight - m_Diameter - 2 * margin);

    m_Pos.setX(qBound(margin, m_Pos.x(), margin + freeX));
    m_Pos.setY(qBound(margin, m_Pos.y(), margin + freeY));

    m_FracX = (double)(m_Pos.x() - margin) / freeX;
    m_FracY = (double)(m_Pos.y() - margin) / freeY;
}

void BoxoBubble::savePosition()
{
    QSettings settings;
    settings.setValue(SER_BUBBLE_X, m_FracX);
    settings.setValue(SER_BUBBLE_Y, m_FracY);
}

QPoint BoxoBubble::toPixels(int windowX, int windowY) const
{
    int w, h;
    SDL_GetWindowSize(m_Window, &w, &h);
    if (w <= 0 || h <= 0) {
        return QPoint(windowX, windowY);
    }

    // Mouse events use window coordinates, which differ from
    // drawable pixels on scaled displays.
    return QPoint(qRound((double)windowX * m_ViewWidth / w),
                  qRound((double)windowY * m_ViewHeight / h));
}

// Where the logo goes inside the square of the button: full height, centered
QRectF BoxoBubble::logoArea() const
{
    qreal width = m_Logo.isNull() ? m_Diameter : (qreal)m_Diameter * m_Logo.width() / m_Logo.height();
    return QRectF(m_Pos.x() + (m_Diameter - width) / 2.0, m_Pos.y(), width, m_Diameter);
}

bool BoxoBubble::hitBubble(const QPoint& p) const
{
    // The shape of the logo: a hexagon standing on its corner
    QRectF area = logoArea();
    if (!area.contains(p)) {
        return false;
    }
    double dx = qAbs(p.x() - area.center().x()) / (area.width() / 2.0);
    double dy = qAbs(p.y() - area.center().y()) / (area.height() / 2.0);
    return dy <= 1.0 - dx / 2.0;
}

int BoxoBubble::hitMenuItem(const QPoint& p) const
{
    if (!m_MenuOpen || !m_MenuRect.contains(p)) {
        return -1;
    }

    QPoint local = p - m_MenuRect.topLeft();
    for (int i = 0; i < m_Items.size(); i++) {
        if (m_Items[i].rect.contains(local)) {
            return i;
        }
    }

    return -1;
}

void BoxoBubble::addItem(Action action, const QString& text, const QString& hint, bool checkable, bool checked)
{
    MenuItem item = {};
    item.action = action;
    item.text = text;
    item.hint = hint;
    item.checkable = checkable;
    item.checked = checked;
    m_Items.append(item);
}

void BoxoBubble::buildMenu()
{
    Uint32 windowFlags = SDL_GetWindowFlags(m_Window);
    bool statsShown = m_OverlayManager->isOverlayEnabled(Overlay::OverlayDebug);
    bool linked = m_Clip != nullptr && m_Clip->isUp();

    static const char* const k_QualityNames[] = { QT_TR_NOOP("Performance"), QT_TR_NOOP("Balance"), QT_TR_NOOP("Quality") };

    m_Items.clear();

    if (m_Page == PageMonitor) {
        addItem(ActionBack, tr("‹  Back"));
        m_Items.last().keepOpen = true;

        int screens = linked ? m_Clip->peerScreens() : 0;
        if (screens < 1) {
            // Not known: offer a few, a number without a monitor does nothing
            screens = 3;
        }
        for (int i = 0; i < qMin(screens, 12); i++) {
            addItem(ActionMonitor, tr("Monitor %1").arg(i + 1), QString("Ctrl+Alt+Shift+F%1").arg(i + 1));
            m_Items.last().value = i;
            m_Items.last().separatorBefore = i == 0;
        }
        return;
    }

    if (m_Page == PageQuality) {
        addItem(ActionBack, tr("‹  Back"));
        m_Items.last().keepOpen = true;

        for (int i = 0; i < 3; i++) {
            addItem(ActionQuality, tr(k_QualityNames[i]), QString(), true, i == m_Preferences->qualityPreset);
            m_Items.last().value = i;
            m_Items.last().separatorBefore = i == 0;
        }
        if (m_Preferences->qualityPreset >= 3) {
            // The user's own number from the settings
            addItem(ActionQuality, tr("Custom"),
                    tr("%1 Mbps").arg(QString::number(m_Preferences->bitrateKbps / 1000.0, 'f', 1)), true, true);
            m_Items.last().value = 3;
        }
        return;
    }

    if (m_Page == PageResolution) {
        addItem(ActionBack, tr("‹  Back"));
        m_Items.last().keepOpen = true;

        addItem(ActionResolution, tr("As the window"), QString(), true,
                m_Preferences->resolutionMode == StreamingPreferences::RM_WINDOW);
        m_Items.last().value = StreamingPreferences::RM_WINDOW;
        m_Items.last().separatorBefore = true;
        addItem(ActionResolution, tr("As on that computer"), QString(), true,
                m_Preferences->resolutionMode == StreamingPreferences::RM_HOST);
        m_Items.last().value = StreamingPreferences::RM_HOST;
        addItem(ActionResolution, tr("From the settings"),
                QString("%1×%2").arg(m_Preferences->width).arg(m_Preferences->height), true,
                m_Preferences->resolutionMode == StreamingPreferences::RM_FIXED);
        m_Items.last().value = StreamingPreferences::RM_FIXED;
        return;
    }

    addItem(ActionFullScreen, tr("Full screen"), "Ctrl+Alt+Shift+X", true, !!(windowFlags & SDL_WINDOW_FULLSCREEN));
    addItem(ActionMonitorPage, tr("Monitor"), "›");
    m_Items.last().keepOpen = true;
    addItem(ActionQualityPage, tr("Quality"), "›");
    m_Items.last().keepOpen = true;
    addItem(ActionResolutionPage, tr("Resolution"), "›");
    m_Items.last().keepOpen = true;
    addItem(ActionSystemKeys, tr("Capture system keys"), "Ctrl+Alt+Shift+K", true, m_Input->isSystemKeyCaptureEnabled());
    addItem(ActionGameMouse, tr("Gaming mouse"), "Ctrl+Alt+Shift+M", true, false);
    addItem(ActionStats, tr("Statistics"), "Ctrl+Alt+Shift+S", true, statsShown);

    addItem(ActionPasteText, tr("Paste text from the clipboard"), "Ctrl+Alt+Shift+V");
    m_Items.last().separatorBefore = true;
    addItem(ActionCtrlAltDel, tr("Send Ctrl+Alt+Del"));
    if (linked) {
        addItem(ActionLock, tr("Lock the screen"));
    }
    if (linked && m_Clip->peerPrivacy() >= 0) {
        // The screen there shows a notice, its keyboard and mouse are ignored
        addItem(ActionPrivacy, tr("Privacy mode"), QString(), true, m_Clip->peerPrivacy() > 0);
    }

    addItem(ActionPin, tr("Pin the remote"), QString(), true, m_Pinned);
    m_Items.last().separatorBefore = true;
    addItem(ActionHide, tr("Hide the remote"), HIDE_HINT);
    addItem(ActionMainWindow, tr("Open the BoxoLight window"));

    addItem(ActionMinimize, tr("Minimize"), "Ctrl+Alt+Shift+D");
    m_Items.last().separatorBefore = true;
    addItem(ActionDisconnect, tr("Disconnect"), "Ctrl+Alt+Shift+Q");
    m_Items.last().destructive = true;
}

static QFont menuFont(int pixelSize, bool bold = false)
{
    QFont font = QGuiApplication::font();
    font.setPixelSize(pixelSize);
    font.setBold(bold);
    return font;
}

void BoxoBubble::layoutMenu()
{
    int textSize = qMax(13, qRound(m_Base * 0.27));
    int hintSize = qMax(10, qRound(textSize * 0.72));
    int pad = qRound(textSize * 0.6);
    int rowHeight = qRound(textSize * 2.3);
    int checkWidth = qRound(textSize * 1.6);
    int gap = qRound(textSize * 1.8);

    QFontMetrics textMetrics(menuFont(textSize));
    QFontMetrics hintMetrics(menuFont(hintSize));

    int textWidth = 0, hintWidth = 0;
    for (const MenuItem& item : std::as_const(m_Items)) {
        textWidth = qMax(textWidth, textMetrics.horizontalAdvance(item.text));
        hintWidth = qMax(hintWidth, hintMetrics.horizontalAdvance(item.hint));
    }

    int width = pad + checkWidth + textWidth + gap + hintWidth + 2 * pad;
    int y = pad;
    for (MenuItem& item : m_Items) {
        if (item.separatorBefore) {
            y += pad;
        }
        item.rect = QRect(pad / 2, y, width - pad, rowHeight);
        y += rowHeight;
    }
    int height = y + pad;

    // Open towards the center of the screen
    int spacing = qMax(6, m_Base / 5);
    bool onLeftHalf = m_Pos.x() + m_Diameter / 2 < m_ViewWidth / 2;
    bool onTopHalf = m_Pos.y() + m_Diameter / 2 < m_ViewHeight / 2;

    int x = onLeftHalf ? m_Pos.x() + m_Diameter + spacing : m_Pos.x() - spacing - width;
    int top = onTopHalf ? m_Pos.y() : m_Pos.y() + m_Diameter - height;

    x = qBound(0, x, qMax(0, m_ViewWidth - width));
    top = qBound(0, top, qMax(0, m_ViewHeight - height));

    m_MenuRect = QRect(x, top, width, height);
}

void BoxoBubble::render()
{
    if (m_Diameter <= 0) {
        return;
    }

    QRect bubbleRect(m_Pos, QSize(m_Diameter, m_Diameter));
    QRect bounds;
    if (m_ButtonVisible) {
        bounds = m_MenuOpen ? bubbleRect.united(m_MenuRect) : bubbleRect;
    }

    // The strip at the bottom: a transfer in progress or a short message
    QString stripText;
    bool stripProgress = false;
    if (m_TransferActive) {
        stripText = m_TransferText;
        if (m_TransferFraction >= 0) {
            stripText += QString(" · %1%").arg(qRound(m_TransferFraction * 100));
            stripProgress = true;
        }
        else {
            stripText += "…";
        }
    }
    else if (!m_Toast.isEmpty()) {
        stripText = m_Toast;
    }

    int stripTextSize = qMax(13, qRound(m_Base * 0.28));
    QRect stripRect;
    if (!stripText.isEmpty()) {
        QFont stripFont = QGuiApplication::font();
        stripFont.setPixelSize(stripTextSize);
        int textWidth = QFontMetrics(stripFont).horizontalAdvance(stripText);
        int width = qMin(m_ViewWidth - 16, textWidth + stripTextSize * 3);
        int height = qRound(stripTextSize * 2.6);
        stripRect = QRect((m_ViewWidth - width) / 2, m_ViewHeight - height - qMax(12, m_ViewHeight / 22), width, height);
        bounds = bounds.isNull() ? stripRect : bounds.united(stripRect);
    }

    if (bounds.isNull()) {
        m_OverlayManager->setOverlaySurface(Overlay::OverlayBubble, nullptr, 0, 0);
        return;
    }

    // The renderers expect straight (non-premultiplied) alpha
    QImage image(bounds.size(), QImage::Format_ARGB32);
    image.fill(Qt::transparent);

    {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.translate(-bounds.topLeft());

        // The bubble stays out of the way until the pointer gets near it
        bool active = m_Hovered || m_Pressed || m_MenuOpen;

        if (!stripText.isEmpty()) {
            QColor panel = k_Navy;
            panel.setAlpha(235);
            qreal radius = stripRect.height() / 2.0;
            p.setPen(QPen(QColor(255, 255, 255, 46), 1));
            p.setBrush(panel);
            p.drawRoundedRect(QRectF(stripRect).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

            if (stripProgress) {
                QRectF bar(stripRect.left() + radius, stripRect.bottom() - stripRect.height() * 0.22,
                           stripRect.width() - 2 * radius, qMax(2.0, stripRect.height() * 0.08));
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(255, 255, 255, 40));
                p.drawRoundedRect(bar, bar.height() / 2, bar.height() / 2);
                bar.setWidth(bar.width() * m_TransferFraction);
                p.setBrush(k_Accent);
                p.drawRoundedRect(bar, bar.height() / 2, bar.height() / 2);
            }

            QFont stripFont = QGuiApplication::font();
            stripFont.setPixelSize(stripTextSize);
            p.setFont(stripFont);
            p.setPen(k_Ice);
            QRect textRect = stripRect.adjusted(stripTextSize, 0, -stripTextSize, stripProgress ? -stripRect.height() / 6 : 0);
            p.drawText(textRect, Qt::AlignCenter,
                       QFontMetrics(stripFont).elidedText(stripText, Qt::ElideMiddle, textRect.width()));
        }

        p.setOpacity((active ? m_Preferences->bubbleHoverOpacity : m_Preferences->bubbleIdleOpacity) / 100.0);

        // The button is the logo itself: the same six-sided shape with soft
        // corners, edge to edge, nothing around it.
        QRectF logoRect = logoArea();
        if (m_ButtonVisible && !m_Logo.isNull()) {
            QSize size = logoRect.size().toSize();
            if (m_LogoScaled.size() != size) {
                m_LogoScaled = m_Logo.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            }
            p.drawImage(logoRect.topLeft(), m_LogoScaled);
        }

        if (m_ButtonVisible && m_Pinned) {
            // A small dot on the upper right side: the button doesn't move
            qreal r = m_Diameter / 2.0;
            qreal d = qMax(5.0, m_Diameter * 0.13);
            QPointF center(bubbleRect.left() + r + 0.29 * r, bubbleRect.top() + r - 0.50 * r);
            p.setPen(QPen(k_Navy, qMax(1.0, d / 6)));
            p.setBrush(k_Accent);
            p.drawEllipse(center, d / 2, d / 2);
        }

        p.setOpacity(1.0);

        if (m_MenuOpen && m_ButtonVisible) {
            int textSize = qMax(13, qRound(m_Base * 0.27));
            int hintSize = qMax(10, qRound(textSize * 0.72));
            int pad = qRound(textSize * 0.6);
            int checkWidth = qRound(textSize * 1.6);
            qreal radius = textSize * 0.7;

            QColor panel = k_Navy;
            panel.setAlpha(242);
            p.setPen(QPen(QColor(255, 255, 255, 46), 1));
            p.setBrush(panel);
            p.drawRoundedRect(QRectF(m_MenuRect).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

            p.translate(m_MenuRect.topLeft());

            for (int i = 0; i < m_Items.size(); i++) {
                const MenuItem& item = m_Items[i];

                if (item.separatorBefore) {
                    int y = item.rect.top() - pad / 2;
                    p.setPen(QPen(QColor(255, 255, 255, 36), 1));
                    p.drawLine(QPointF(pad, y + 0.5), QPointF(m_MenuRect.width() - pad, y + 0.5));
                }

                if (i == m_HoveredItem) {
                    QColor hover = item.destructive ? k_Danger : k_Accent;
                    hover.setAlpha(i == m_PressedItem ? 110 : 64);
                    p.setPen(Qt::NoPen);
                    p.setBrush(hover);
                    p.drawRoundedRect(item.rect, radius * 0.6, radius * 0.6);
                }

                QColor textColor = item.destructive ? k_Danger : k_Ice;

                if (item.checkable) {
                    // A small switch-like dot: filled when the option is on
                    qreal d = textSize * 0.62;
                    QRectF dot(item.rect.left() + pad + (checkWidth - pad - d) / 2,
                               item.rect.center().y() + 0.5 - d / 2, d, d);
                    p.setPen(QPen(item.checked ? k_Accent : QColor(255, 255, 255, 90), qMax(1.5, d / 6)));
                    p.setBrush(item.checked ? k_Accent : Qt::transparent);
                    p.drawEllipse(dot);
                }

                QRect textRect = item.rect.adjusted(pad / 2 + checkWidth, 0, -pad, 0);
                p.setFont(menuFont(textSize));
                p.setPen(textColor);
                p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, item.text);

                QColor hintColor = textColor;
                hintColor.setAlpha(120);
                p.setFont(menuFont(hintSize));
                p.setPen(hintColor);
                p.drawText(textRect, Qt::AlignVCenter | Qt::AlignRight, item.hint);
            }
        }
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, image.width(), image.height(), 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return;
    }

    for (int y = 0; y < image.height(); y++) {
        memcpy((Uint8*)surface->pixels + y * surface->pitch, image.constScanLine(y), image.width() * 4);
    }

    // The overlay manager owns the surface now
    m_OverlayManager->setOverlaySurface(Overlay::OverlayBubble, surface, bounds.x(), bounds.y());
}

void BoxoBubble::refresh()
{
    updateGeometry();
    if (m_MenuOpen) {
        buildMenu();
        layoutMenu();
    }
    render();
}

void BoxoBubble::closeMenu()
{
    if (m_MenuOpen) {
        m_MenuOpen = false;
        m_HoveredItem = -1;
        m_PressedItem = -1;
        render();
    }
}

void BoxoBubble::notifyMouseLeave()
{
    if (m_Hovered || m_HoveredItem != -1) {
        m_Hovered = false;
        m_HoveredItem = -1;
        render();
    }
}

void BoxoBubble::setButtonVisible(bool visible)
{
    m_ButtonVisible = visible;
    m_MenuOpen = false;
    m_Hovered = false;
    m_Pressed = false;
    m_Dragging = false;
    m_HoveredItem = -1;
    m_PressedItem = -1;
    render();
}

void BoxoBubble::showToast(const QString& text, int durationMs)
{
    m_Toast = text;
    m_ToastDuration = durationMs;
    m_ToastTimer.start();
    render();
}

void BoxoBubble::tick()
{
    bool changed = false;

    if (!m_Toast.isEmpty() && m_ToastTimer.hasExpired(m_ToastDuration)) {
        m_Toast.clear();
        changed = true;
    }

    QString text;
    double fraction = 0;
    bool active = m_Clip != nullptr && m_Clip->transfer(text, fraction);
    if (active != m_TransferActive || (active && (text != m_TransferText ||
                                                  qRound(fraction * 100) != qRound(m_TransferFraction * 100)))) {
        m_TransferActive = active;
        m_TransferText = text;
        m_TransferFraction = fraction;
        changed = true;
    }

    if (changed) {
        render();
    }
}

// Virtual key codes of Windows, pressed in order and released in reverse
void BoxoBubble::sendHostKeys(const QVector<short>& keys)
{
    char modifiers = 0;
    auto flag = [](short key) -> char {
        switch (key) {
        case 0xA2: return MODIFIER_CTRL;
        case 0xA4: return MODIFIER_ALT;
        case 0xA0: return MODIFIER_SHIFT;
        default: return 0;
        }
    };

    for (short key : keys) {
        modifiers |= flag(key);
        LiSendKeyboardEvent((short)(0x8000 | key), KEY_ACTION_DOWN, modifiers);
    }
    for (int i = keys.size() - 1; i >= 0; i--) {
        modifiers &= ~flag(keys[i]);
        LiSendKeyboardEvent((short)(0x8000 | keys[i]), KEY_ACTION_UP, modifiers);
    }
}

void BoxoBubble::perform(const MenuItem& item)
{
    switch (item.action) {
    case ActionFullScreen:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleFullScreen);
        break;
    case ActionSystemKeys:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleKeyboardGrab);
        break;
    case ActionGameMouse:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleMouseMode);
        break;
    case ActionStats:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleStatsOverlay);
        break;
    case ActionPasteText:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboPasteText);
        break;
    case ActionMinimize:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleMinimize);
        break;
    case ActionDisconnect:
        m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboQuit);
        break;

    case ActionMonitorPage:
        m_Page = PageMonitor;
        break;
    case ActionQualityPage:
        m_Page = PageQuality;
        break;
    case ActionResolutionPage:
        m_Page = PageResolution;
        break;
    case ActionBack:
        m_Page = PageMain;
        break;

    case ActionMonitor:
        // The host switches the monitor it shows on Ctrl+Alt+Shift+F<n>
        sendHostKeys({ 0xA2, 0xA4, 0xA0, (short)(0x70 + item.value) });
        showToast(tr("Monitor %1").arg(item.value + 1), 2500);
        break;

    case ActionQuality:
        // The stream takes the new bitrate in a moment, in this same window (Session::exec)
        if (item.value < 3 && item.value != m_Preferences->qualityPreset) {
            m_Preferences->qualityPreset = item.value;
            m_Preferences->autoAdjustBitrate = true;
            m_Preferences->bitrateKbps = StreamingPreferences::presetBitrate(item.value, m_Preferences->width, m_Preferences->height,
                                                                             m_Preferences->fps, m_Preferences->enableYUV444);
            m_Preferences->save();
        }
        break;

    case ActionResolution:
        if (item.value != m_Preferences->resolutionMode) {
            m_Preferences->resolutionMode = item.value;
            m_Preferences->save();
        }
        break;

    case ActionPrivacy:
        if (m_Clip != nullptr) {
            bool on = m_Clip->peerPrivacy() > 0;
            m_Clip->sendCommand(on ? "privacy off" : "privacy on");
            showToast(on ? tr("Privacy mode is off: the screen there shows the desktop again") :
                           tr("Privacy mode: the screen there is hidden, its keyboard and mouse are off"), 4000);
        }
        break;

    case ActionCtrlAltDel:
        sendHostKeys({ 0xA2, 0xA4, 0x2E });
        break;

    case ActionLock:
        if (m_Clip != nullptr) {
            m_Clip->sendCommand("lock");
            showToast(tr("The screen of the remote computer is locked"), 3000);
        }
        break;

    case ActionPin:
        m_Pinned = !m_Pinned;
        QSettings().setValue(SER_BUBBLE_PINNED, m_Pinned);
        showToast(m_Pinned ? tr("The remote is pinned: it cannot be moved until you unpin it") :
                             tr("The remote can be dragged"), 3000);
        break;

    case ActionHide:
        setButtonVisible(false);
        showToast(tr("The remote is hidden. To bring it back: %1").arg(HIDE_HINT), 6000);
        break;

    case ActionMainWindow:
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN) {
            // It would open behind the full-screen picture
            m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboToggleMinimize);
        }
        else {
            m_Input->performSpecialKeyCombo(SdlInputHandler::KeyComboUngrabInput);
        }
        BoxoShell::showMainWindow();
        break;
    }
}

bool BoxoBubble::handleMouseButtonEvent(SDL_MouseButtonEvent* event)
{
    if (event->which == SDL_TOUCH_MOUSEID) {
        return false;
    }

    if (event->state == SDL_RELEASED) {
        if (event->button != SDL_BUTTON_LEFT) {
            return false;
        }

        if (m_SwallowRelease) {
            // This release belongs to a press that we consumed
            m_SwallowRelease = false;
            return true;
        }

        if (m_PressedItem != -1) {
            int item = hitMenuItem(toPixels(event->x, event->y));
            int pressedItem = m_PressedItem;
            m_PressedItem = -1;

            if (item == pressedItem) {
                MenuItem chosen = m_Items[item];
                if (chosen.keepOpen) {
                    // Another page of the menu
                    perform(chosen);
                    m_HoveredItem = -1;
                    buildMenu();
                    layoutMenu();
                    render();
                }
                else {
                    closeMenu();
                    perform(chosen);
                }
            }
            else {
                render();
            }
            return true;
        }

        if (m_Pressed) {
            bool wasDragging = m_Dragging;
            m_Pressed = false;
            m_Dragging = false;

            if (wasDragging) {
                savePosition();
            }
            else {
                // A plain click toggles the menu
                m_MenuOpen = !m_MenuOpen;
                m_Page = PageMain;
                m_HoveredItem = -1;
                if (m_MenuOpen) {
                    buildMenu();
                    layoutMenu();
                }
            }

            m_Hovered = hitBubble(toPixels(event->x, event->y));
            render();
            return true;
        }

        return false;
    }

    if (!isUsable()) {
        return false;
    }

    QPoint p = toPixels(event->x, event->y);
    bool onBubble = hitBubble(p);
    bool onMenu = m_MenuOpen && m_MenuRect.contains(p);

    if (!onBubble && !onMenu) {
        if (m_MenuOpen) {
            // Clicking elsewhere only dismisses the menu
            closeMenu();
            m_SwallowRelease = event->button == SDL_BUTTON_LEFT;
            return true;
        }
        return false;
    }

    if (event->button != SDL_BUTTON_LEFT) {
        // Don't leak other buttons through the bubble to the host
        return true;
    }

    if (onBubble) {
        m_Pressed = true;
        m_Dragging = false;
        m_PressPoint = p;
        m_GrabOffset = p - m_Pos;
        render();
    }
    else {
        m_PressedItem = hitMenuItem(p);
        m_HoveredItem = m_PressedItem;
        if (m_PressedItem == -1) {
            m_SwallowRelease = true;
        }
        render();
    }

    return true;
}

bool BoxoBubble::handleMouseMotionEvent(SDL_MouseMotionEvent* event)
{
    if (event->which == SDL_TOUCH_MOUSEID || !isUsable()) {
        return false;
    }

    QPoint p = toPixels(event->x, event->y);

    if (m_Pressed) {
        if (!m_Pinned && !m_Dragging && (p - m_PressPoint).manhattanLength() > qMax(6, m_Diameter / 8)) {
            m_Dragging = true;
            m_MenuOpen = false;
        }

        if (m_Dragging) {
            m_Pos = p - m_GrabOffset;
            clampPosition();
            render();
        }
        return true;
    }

    bool onBubble = hitBubble(p);
    int item = hitMenuItem(p);
    bool onMenu = m_MenuOpen && m_MenuRect.contains(p);

    if (onBubble != m_Hovered || item != m_HoveredItem) {
        m_Hovered = onBubble;
        m_HoveredItem = item;
        render();
    }

    // Keep the host pointer still while we are interacting with the overlay
    return onBubble || onMenu || m_PressedItem != -1;
}

bool BoxoBubble::handleKeyEvent(SDL_KeyboardEvent* event)
{
    // Ctrl+Alt+Shift+B hides the button and brings it back
    if (event->keysym.sym == SDLK_b &&
            (event->keysym.mod & KMOD_CTRL) && (event->keysym.mod & KMOD_ALT) && (event->keysym.mod & KMOD_SHIFT)) {
        if (event->state == SDL_PRESSED && !event->repeat) {
            bool show = !m_ButtonVisible;
            setButtonVisible(show);
            showToast(show ? tr("The remote is back on screen") : tr("The remote is hidden. To bring it back: %1").arg(HIDE_HINT), show ? 2000 : 6000);
        }
        return true;
    }

    if (m_MenuOpen && event->keysym.sym == SDLK_ESCAPE) {
        if (event->state == SDL_PRESSED) {
            closeMenu();
        }
        return true;
    }

    return false;
}
