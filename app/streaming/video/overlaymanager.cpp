#include "overlaymanager.h"
#include "path.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QString>
#include <QStringList>

#include <string.h>

using namespace Overlay;

OverlayManager::OverlayManager() :
    m_Renderer(nullptr),
    m_FontData(Path::readDataFile("ModeSeven.ttf"))
{
    memset(m_Overlays, 0, sizeof(m_Overlays));

    m_Overlays[OverlayType::OverlayDebug].color = {0xD0, 0xD0, 0x00, 0xFF};
    m_Overlays[OverlayType::OverlayDebug].fontSize = 20;

    m_Overlays[OverlayType::OverlayStatusUpdate].color = {0xCC, 0x00, 0x00, 0xFF};
    m_Overlays[OverlayType::OverlayStatusUpdate].fontSize = 36;

    // While TTF will usually not be initialized here, it is valid for that not to
    // be the case, since Session destruction is deferred and could overlap with
    // the lifetime of a new Session object.
    //SDL_assert(TTF_WasInit() == 0);

    if (TTF_Init() != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "TTF_Init() failed: %s",
                    TTF_GetError());
        return;
    }
}

OverlayManager::~OverlayManager()
{
    for (int i = 0; i < OverlayType::OverlayMax; i++) {
        if (m_Overlays[i].surface != nullptr) {
            SDL_FreeSurface(m_Overlays[i].surface);
        }
        if (m_Overlays[i].font != nullptr) {
            TTF_CloseFont(m_Overlays[i].font);
        }
    }

    TTF_Quit();

    // For similar reasons to the comment in the constructor, this will usually,
    // but not always, deinitialize TTF. In the cases where Session objects overlap
    // in lifetime, there may be an additional reference on TTF for the new Session
    // that means it will not be cleaned up here.
    //SDL_assert(TTF_WasInit() == 0);
}

bool OverlayManager::isOverlayEnabled(OverlayType type)
{
    return m_Overlays[type].enabled;
}

char* OverlayManager::getOverlayText(OverlayType type)
{
    return m_Overlays[type].text;
}

void OverlayManager::updateOverlayText(OverlayType type, const char* text)
{
    SDL_utf8strlcpy(m_Overlays[type].text, text, sizeof(m_Overlays[0].text));
    setOverlayTextUpdated(type);
}

int OverlayManager::getOverlayMaxTextLength()
{
    return sizeof(m_Overlays[0].text);
}

int OverlayManager::getOverlayFontSize(OverlayType type)
{
    return m_Overlays[type].fontSize;
}

SDL_Surface* OverlayManager::getUpdatedOverlaySurface(OverlayType type)
{
    // If a new surface is available, return it. If not, return nullptr.
    // Caller must free the surface on success.
    return (SDL_Surface*)SDL_AtomicSetPtr((void**)&m_Overlays[type].surface, nullptr);
}

void OverlayManager::setOverlayTextUpdated(OverlayType type)
{
    // Only update the overlay state if it's enabled. If it's not enabled,
    // the renderer has already been notified by setOverlayState().
    if (m_Overlays[type].enabled) {
        notifyOverlayUpdated(type);
    }
}

void OverlayManager::setOverlayState(OverlayType type, bool enabled)
{
    bool stateChanged = m_Overlays[type].enabled != enabled;

    m_Overlays[type].enabled = enabled;

    if (stateChanged) {
        if (!enabled) {
            // Set the text to empty string on disable
            m_Overlays[type].text[0] = 0;
        }

        notifyOverlayUpdated(type);
    }
}

SDL_Color OverlayManager::getOverlayColor(OverlayType type)
{
    return m_Overlays[type].color;
}

void OverlayManager::setOverlaySurface(OverlayType type, SDL_Surface* surface, int x, int y)
{
    QReadLocker lock(&m_OverlayRendererLock);

    SDL_AtomicSet(&m_Overlays[type].x, x);
    SDL_AtomicSet(&m_Overlays[type].y, y);
    m_Overlays[type].enabled = surface != nullptr;

    SDL_Surface* oldSurface = (SDL_Surface*)SDL_AtomicSetPtr((void**)&m_Overlays[type].surface, surface);

    if (m_Renderer != nullptr) {
        m_Renderer->notifyOverlayUpdated(type);
    }

    if (oldSurface != nullptr) {
        SDL_FreeSurface(oldSurface);
    }
}

void OverlayManager::getOverlayOrigin(OverlayType type, int, int viewportHeight,
                                      int, int overlayHeight, int* x, int* y)
{
    switch (type) {
    case OverlayStatusUpdate:
        // Bottom left
        *x = 0;
        *y = SDL_max(0, viewportHeight - overlayHeight);
        break;
    case OverlayBubble:
        *x = SDL_AtomicGet(&m_Overlays[type].x);
        *y = SDL_AtomicGet(&m_Overlays[type].y);
        break;
    default:
        // Top left
        *x = 0;
        *y = 0;
        break;
    }
}

void OverlayManager::setOverlayRenderer(IOverlayRenderer* renderer)
{
    QWriteLocker lock(&m_OverlayRendererLock);
    m_Renderer = renderer;
}

void OverlayManager::notifyOverlayUpdated(OverlayType type)
{
    QReadLocker lock(&m_OverlayRendererLock);

    if (m_Renderer == nullptr) {
        return;
    }

    // Exchange the old surface with the new one
    SDL_Surface* oldSurface = (SDL_Surface*)SDL_AtomicSetPtr(
        (void**)&m_Overlays[type].surface,
        m_Overlays[type].enabled ? renderPanel(type, m_Overlays[type].text)
            : nullptr);

    // Notify the renderer
    m_Renderer->notifyOverlayUpdated(type);

    // Free the old surface
    if (oldSurface != nullptr) {
        SDL_FreeSurface(oldSurface);
    }
}

SDL_Surface* OverlayManager::RenderTextOutlinedWrapped(TTF_Font* font, const char* text, SDL_Color textColor, SDL_Color outlineColor, int outlineWidth, int wrapWidth) {
    if (text == nullptr || text[0] == '\0') {
        return nullptr;
    }

    int oldOutline = TTF_GetFontOutline(font);
    TTF_SetFontOutline(font, outlineWidth);

    // Verify that the string won't require wrapping (which could cause the outline and the text
    // to diverge due to different wrapping positions).
    //
    // FIXME: We do this rather than just disabling wrapping entirely (wrapWidth = 0) because we
    // need further testing to ensure that all renderers can handle non-NPOT overlay textures.
    for (const QString& line : QString(text).split('\n')) {
        int extent, count;
        if (TTF_MeasureUTF8(font, line.toUtf8(), wrapWidth, &extent, &count) == 0 && count < line.size()) {
            // If it requires wrapping, render it without the outline
            TTF_SetFontOutline(font, oldOutline);
            return TTF_RenderUTF8_Blended_Wrapped(font, text, textColor, wrapWidth);
        }
    }

    // Draw text twice, but outline is a bit bigger
    auto outlineSurface = TTF_RenderUTF8_Blended_Wrapped(font, text, outlineColor, wrapWidth);
    TTF_SetFontOutline(font, 0);
    auto textSurface = TTF_RenderUTF8_Blended_Wrapped(font, text, textColor, wrapWidth);
    TTF_SetFontOutline(font, oldOutline);

    if (outlineSurface == nullptr || textSurface == nullptr) {
        SDL_FreeSurface(outlineSurface);
        SDL_FreeSurface(textSurface);
        return nullptr;
    }

    // Merge the texts
    SDL_Rect dst = { outlineWidth, outlineWidth, textSurface->w, textSurface->h };
    SDL_BlitSurface(textSurface, nullptr, outlineSurface, &dst);

    SDL_FreeSurface(textSurface);
    return outlineSurface;
}



// BoxoLight: the statistics and the warnings as a translucent rounded panel,
// drawn with the fonts of the system (the bitmap font this used to be drawn
// with has no Cyrillic letters).
//
// The statistics are lines of "what: how much"; they are set in two columns.
// A warning is a heading and, below it, what to do about it.
SDL_Surface* OverlayManager::renderPanel(OverlayType type, const char* utf8)
{
    const QStringList lines = QString::fromUtf8(utf8).split('\n', Qt::SkipEmptyParts);
    if (lines.isEmpty()) {
        return nullptr;
    }

    bool warning = type == OverlayStatusUpdate;
    qreal scale = qMax<qreal>(1.0, qGuiApp != nullptr ? qGuiApp->devicePixelRatio() : 1.0);
    auto px = [scale](qreal value) { return (int)qRound(value * scale); };

    QFont font = QGuiApplication::font();
    font.setPixelSize(px(warning ? 15 : 13));
    QFont bold = font;
    bold.setBold(true);
    QFontMetrics metrics(font), boldMetrics(bold);

    int margin = px(14), padX = px(16), padY = px(12), gap = px(18), dot = warning ? px(10) + px(10) : 0;
    int lineHeight = metrics.height() + px(warning ? 4 : 5);

    // What to draw where
    struct Row { QString left, right; };
    QList<Row> rows;
    int leftWidth = 0, rightWidth = 0;
    for (const QString& line : lines) {
        Row row;
        int colon = warning ? -1 : line.indexOf(": ");
        if (colon > 0) {
            row.left = line.left(colon);
            row.right = line.mid(colon + 2);
        }
        else {
            row.left = line;
        }
        bool heading = warning && rows.isEmpty();
        leftWidth = qMax(leftWidth, (heading ? boldMetrics : metrics).horizontalAdvance(row.left));
        rightWidth = qMax(rightWidth, boldMetrics.horizontalAdvance(row.right));
        rows.append(row);
    }

    int panelWidth = padX * 2 + dot + leftWidth + (rightWidth > 0 ? gap + rightWidth : 0);
    int panelHeight = padY * 2 + lineHeight * rows.size() - px(4);

    QImage image(panelWidth + margin * 2, panelHeight + margin * 2, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::TextAntialiasing);

        QRectF panel(margin + 0.5, margin + 0.5, panelWidth - 1, panelHeight - 1);
        QPainterPath path;
        path.addRoundedRect(panel, px(14), px(14));
        painter.fillPath(path, warning ? QColor(44, 14, 20, 205) : QColor(11, 18, 28, 190));
        painter.setPen(QPen(warning ? QColor(255, 110, 110, 150) : QColor(79, 163, 227, 90), 1));
        painter.drawPath(path);

        int x = margin + padX, y = margin + padY;
        if (warning) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(255, 96, 96));
            painter.drawEllipse(QRectF(x, y + (metrics.height() - px(10)) / 2.0, px(10), px(10)));
            x += dot;
        }

        for (int i = 0; i < rows.size(); i++) {
            int baseline = y + i * lineHeight + metrics.ascent();
            if (warning) {
                painter.setFont(i == 0 ? bold : font);
                painter.setPen(i == 0 ? QColor(255, 150, 150) : QColor(255, 205, 205, 215));
                painter.drawText(x, baseline, rows[i].left);
                continue;
            }
            painter.setFont(font);
            painter.setPen(QColor(190, 208, 226, 215));
            painter.drawText(x, baseline, rows[i].left);
            if (!rows[i].right.isEmpty()) {
                painter.setFont(bold);
                painter.setPen(QColor(234, 244, 252));
                painter.drawText(x + leftWidth + gap, baseline, rows[i].right);
            }
        }
    }

    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, image.width(), image.height(), 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return nullptr;
    }
    for (int row = 0; row < image.height(); row++) {
        memcpy((Uint8*)surface->pixels + row * surface->pitch, image.constScanLine(row), (size_t)image.width() * 4);
    }
    return surface;
}
