#pragma once

#include <QObject>
#include <QString>
#include <QVector>

#include <functional>

class QPlatformSystemTrayIcon;
class QPlatformMenu;
class QPlatformMenuItem;

// BoxoLight: the icon in the system tray, with a menu. Uses the tray of the
// platform directly, so it needs neither widgets nor QML and works both in
// the window process and in the background agent.
class BoxoTray : public QObject
{
    Q_OBJECT

public:
    struct Item {
        QString text;                   // empty for a separator
        std::function<void()> action;   // none for a caption
    };

    explicit BoxoTray(QObject* parent = nullptr);
    ~BoxoTray();

    static bool available();

    // Returns false if the desktop has no tray
    bool show(const QString& toolTip, const QVector<Item>& items);
    void hide();
    bool isShown() const { return m_Tray != nullptr; }

    // Who is connected, written next to the logo in one pill (Linux: the top
    // panel shows wide icons). Empty: the logo alone. Elsewhere it only
    // changes the tooltip.
    void setLabel(const QString& label);

    // A notification next to the icon (nothing happens without the icon)
    void showMessage(const QString& title, const QString& text);

signals:
    // The icon itself was clicked
    void activated();

private:
    QPlatformSystemTrayIcon* m_Tray = nullptr;
    QPlatformMenu* m_Menu = nullptr;
    QVector<QPlatformMenuItem*> m_Items;
    QString m_ToolTip;
    QString m_Label;
    QString m_IconFile;

    void applyIcon();
};
