#pragma once

#include <QCoreApplication>
#include <QHash>
#include <QString>
#include <QTranslator>
#include <QVariantList>

// The texts of the program are written in English right in the code and
// wrapped into qsTr() in QML, tr() in QObject classes and Tr() elsewhere.
// Every other language is one JSON file in app/languages:
//
//   { "language": "Русский", "strings": { "Connect": "Подключиться", ... } }
//
// The files are built into the program. A file with the same layout put into
// the "languages" folder next to the program, or in its data folder, is
// picked up too - this is how a new translation is tried out without
// building anything. scripts/update-languages.py keeps the files in step
// with the code.
class BoxoLang : public QTranslator
{
public:
    // "en", "ru", ... - what the program speaks right now
    static QString current();

    // { code, name } for the settings page; English is always there
    static QVariantList available();

    // The saved choice: a code, or an empty string to follow the system
    static QString saved();
    static void save(const QString& code);

    // Loads the language for the saved choice. Safe to call again after
    // the choice has changed. Returns true if the language is another one now.
    static bool apply();

    QString translate(const char* context, const char* sourceText,
                      const char* disambiguation = nullptr, int n = -1) const override;
    bool isEmpty() const override { return false; }

private:
    QHash<QByteArray, QString> m_Strings;
};

// For code outside QObject classes
inline QString Tr(const char* text)
{
    return QCoreApplication::translate("BoxoLight", text);
}
