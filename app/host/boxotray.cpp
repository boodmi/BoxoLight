#include "boxotray.h"

#include <QIcon>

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
    m_Tray->updateIcon(QIcon(":/res/boxolith.png"));
    m_Tray->updateToolTip(toolTip);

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
