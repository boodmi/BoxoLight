#include "boxotray.h"
#include "backend/boxolang.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QIconEngine>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QStandardPaths>

#include <private/qguiapplication_p.h>
#include <qpa/qplatformmenu.h>
#include <qpa/qplatformsystemtrayicon.h>
#include <qpa/qplatformtheme.h>

BoxoTray::BoxoTray(QObject* parent)
    : QObject(parent)
{
}

BoxoTray::~BoxoTray()
{
    hide();
}

bool BoxoTray::available()
{
    QPlatformTheme* theme = QGuiApplicationPrivate::platformTheme();
    if (theme == nullptr) {
        return false;
    }

    QPlatformSystemTrayIcon* tray = theme->createPlatformSystemTrayIcon();
    if (tray == nullptr) {
        return false;
    }

    bool result = tray->isSystemTrayAvailable();
    delete tray;
    return result;
}

bool BoxoTray::show(const QString& toolTip, const QVector<Item>& items)
{
    hide();

    QPlatformTheme* theme = QGuiApplicationPrivate::platformTheme();
    QPlatformSystemTrayIcon* tray = theme != nullptr ? theme->createPlatformSystemTrayIcon() : nullptr;
    if (tray == nullptr) {
        return false;
    }
    if (!tray->isSystemTrayAvailable()) {
        delete tray;
        return false;
    }

    m_Tray = tray;
    m_Tray->init();
    m_ToolTip = toolTip;
    applyIcon();

    m_Menu = m_Tray->createMenu();
    if (m_Menu != nullptr) {
        for (const Item& item : items) {
            QPlatformMenuItem* menuItem = m_Menu->createMenuItem();
            if (menuItem == nullptr) {
                continue;
            }

            if (item.text.isEmpty()) {
                menuItem->setIsSeparator(true);
            }
            else {
                menuItem->setText(item.text);
                menuItem->setEnabled((bool)item.action);
                if (item.action) {
                    std::function<void()> action = item.action;
                    connect(menuItem, &QPlatformMenuItem::activated, this, [action]() {
                        action();
                    }, Qt::QueuedConnection);
                }
            }

            m_Menu->insertMenuItem(menuItem, nullptr);
            m_Items.append(menuItem);
        }
        m_Tray->updateMenu(m_Menu);
    }

    connect(m_Tray, &QPlatformSystemTrayIcon::activated, this,
            [this](QPlatformSystemTrayIcon::ActivationReason reason) {
        if (reason == QPlatformSystemTrayIcon::Trigger || reason == QPlatformSystemTrayIcon::DoubleClick) {
            emit activated();
        }
    });

    return true;
}

void BoxoTray::hide()
{
    if (m_Tray == nullptr) {
        return;
    }

    if (!m_IconFile.isEmpty()) {
        QFile::remove(m_IconFile);
        m_IconFile.clear();
    }

    m_Tray->disconnect(this);
    m_Tray->cleanup();
    delete m_Tray;
    m_Tray = nullptr;

    qDeleteAll(m_Items);
    m_Items.clear();
    delete m_Menu;
    m_Menu = nullptr;
}

void BoxoTray::showMessage(const QString& title, const QString& text)
{
    if (m_Tray != nullptr && m_Tray->supportsMessages()) {
        m_Tray->showMessage(title, text, QIcon(":/res/boxolith.png"),
                            QPlatformSystemTrayIcon::Information, 8000);
    }
}

#ifdef Q_OS_LINUX
// An icon that is a file on the disk and says so. The tray of the desktop is
// told the name of an icon when there is one, and only for an icon it loads
// from a file itself does the top panel of GNOME keep the proportions: what
// is sent as pixels is squeezed into a square.
class FileIconEngine : public QIconEngine
{
public:
    FileIconEngine(const QString& path, const QImage& image) : m_Path(path), m_Image(image) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode, QIcon::State) override
    {
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->drawImage(rect, m_Image);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode, QIcon::State) override
    {
        return QPixmap::fromImage(m_Image.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }

    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override
    {
        return m_Image.size().scaled(size, Qt::KeepAspectRatio);
    }

    QList<QSize> availableSizes(QIcon::Mode, QIcon::State) override
    {
        return { m_Image.size() };
    }

    QString iconName() override { return m_Path; }

    // "No pixels": the tray is then sent the name of the file alone. With
    // pixels next to it the panel of GNOME prefers them and squeezes the
    // picture into a square, which leaves a pill a few pixels high.
    bool isNull() override { return true; }
    QIconEngine* clone() const override { return new FileIconEngine(m_Path, m_Image); }

private:
    QString m_Path;
    QImage m_Image;
};

// The logo at the left end of a pill, the name after it up to the right end.
// The panel draws a wide icon in its own pixels, as large as the file is, so
// the picture is made in the height of the panel's icons.
static QImage labelImage(const QString& label)
{
    const int height = 24;
    QImage logo = QImage(":/res/boxolith.png").scaledToHeight(16, Qt::SmoothTransformation);

    QFont font = QGuiApplication::font();
    font.setPixelSize(13);
    font.setWeight(QFont::DemiBold);
    QFontMetrics metrics(font);
    QString text = metrics.elidedText(label, Qt::ElideRight, 220);

    int padLeft = 9, gap = 9, padRight = 16;
    int width = qMax(120, padLeft + logo.width() + gap + metrics.horizontalAdvance(text) + padRight);

    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    QRectF pill(0.5, 0.5, width - 1, height - 1);
    QPainterPath path;
    path.addRoundedRect(pill, pill.height() / 2, pill.height() / 2);
    painter.fillPath(path, QColor(79, 163, 227, 80));
    painter.setPen(QPen(QColor(127, 193, 245, 190), 1));
    painter.drawPath(path);

    painter.drawImage(padLeft, (height - logo.height()) / 2, logo);
    painter.setFont(font);
    painter.setPen(QColor(255, 255, 255));
    painter.drawText(QRect(padLeft + logo.width() + gap, 0, width, height - 1), Qt::AlignVCenter | Qt::AlignLeft, text);
    return image;
}
#endif

void BoxoTray::applyIcon()
{
    if (m_Tray == nullptr) {
        return;
    }

    QIcon icon(":/res/boxolith.png");
#ifdef Q_OS_LINUX
    QString previous = m_IconFile;
    m_IconFile.clear();
    if (!m_Label.isEmpty()) {
        // A new name every time: the panel remembers icons by their names
        static int counter = 0;
        QString directory = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (directory.isEmpty()) {
            directory = QDir::tempPath();
        }
        QString path = QString("%1/boxolight-tray-%2-%3.png").arg(directory).arg(QCoreApplication::applicationPid()).arg(++counter);
        QImage image = labelImage(m_Label);
        if (image.save(path)) {
            m_IconFile = path;
            icon = QIcon(new FileIconEngine(path, image));
        }
    }
#endif
    m_Tray->updateIcon(icon);
    m_Tray->updateToolTip(m_Label.isEmpty() ? m_ToolTip : QString(Tr("BoxoLight — connected: %1")).arg(m_Label));
#ifdef Q_OS_LINUX
    if (!previous.isEmpty()) {
        QFile::remove(previous);
    }
#endif
}

void BoxoTray::setLabel(const QString& label)
{
    QString text = label.simplified().left(40);
    if (text != m_Label) {
        m_Label = text;
        applyIcon();
    }
}
