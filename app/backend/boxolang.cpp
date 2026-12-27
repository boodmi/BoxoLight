#include "boxolang.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMap>
#include <QSettings>
#include <QStandardPaths>
#include <QtDebug>

#define SER_UILANGUAGE "uilanguage"

static QString s_Current = "en";
static BoxoLang* s_Translator = nullptr;

// Later folders win, so a file next to the program replaces the built-in one
static QStringList languageFolders()
{
    QStringList folders;
    folders << ":/languages";
    folders << QCoreApplication::applicationDirPath() + "/languages";
    QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!data.isEmpty()) {
        folders << data + "/languages";
    }
    return folders;
}

// code -> file
static QMap<QString, QString> languageFiles()
{
    QMap<QString, QString> files;
    const QStringList folders = languageFolders();
    for (const QString& folder : folders) {
        const QStringList names = QDir(folder).entryList(QStringList() << "*.json", QDir::Files);
        for (const QString& name : names) {
            QString code = name.left(name.length() - 5);
            if (!code.isEmpty() && code != "en") {
                files[code] = folder + "/" + name;
            }
        }
    }
    return files;
}

static QJsonObject readLanguage(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QJsonObject();
    }
    QJsonParseError error;
    QJsonObject object = QJsonDocument::fromJson(file.readAll(), &error).object();
    if (error.error != QJsonParseError::NoError) {
        qWarning() << "Language file" << path << "is broken:" << error.errorString() << "at" << error.offset;
    }
    return object;
}

// "ru_RU" and "ru-RU" match "ru_RU", then "ru"
static QString matchLanguage(const QString& wanted, const QStringList& codes)
{
    QString name = QString(wanted).replace('-', '_');
    for (const QString& code : codes) {
        if (code.compare(name, Qt::CaseInsensitive) == 0) {
            return code;
        }
    }
    QString base = name.section('_', 0, 0);
    for (const QString& code : codes) {
        if (code.compare(base, Qt::CaseInsensitive) == 0) {
            return code;
        }
    }
    return QString();
}

QString BoxoLang::current()
{
    return s_Current;
}

QString BoxoLang::saved()
{
    return QSettings().value(SER_UILANGUAGE).toString();
}

void BoxoLang::save(const QString& code)
{
    QSettings settings;
    if (code.isEmpty()) {
        settings.remove(SER_UILANGUAGE);
    }
    else {
        settings.setValue(SER_UILANGUAGE, code);
    }
}

QVariantList BoxoLang::available()
{
    QVariantList list;
    list.append(QVariantMap{{"code", "en"}, {"name", "English"}});

    const QMap<QString, QString> files = languageFiles();
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        QString name = readLanguage(it.value()).value("language").toString();
        list.append(QVariantMap{{"code", it.key()}, {"name", name.isEmpty() ? it.key() : name}});
    }
    return list;
}

bool BoxoLang::apply()
{
    const QMap<QString, QString> files = languageFiles();
    QStringList codes = files.keys();
    codes << "en";

    // The saved choice, then the languages of the system in the order the
    // user has them. Anything we have no file for is English.
    QString code;
    QString choice = qEnvironmentVariable("BOXOLIGHT_LANGUAGE", saved());
    if (!choice.isEmpty()) {
        code = matchLanguage(choice, codes);
    }
    if (code.isEmpty()) {
        const QStringList system = QLocale::system().uiLanguages();
        if (!system.isEmpty()) {
            code = matchLanguage(system.first(), codes);
        }
    }
    if (code.isEmpty()) {
        code = "en";
    }

    BoxoLang* translator = nullptr;
    if (code != "en") {
        translator = new BoxoLang();
        const QJsonObject strings = readLanguage(files.value(code)).value("strings").toObject();
        for (auto it = strings.constBegin(); it != strings.constEnd(); ++it) {
            QString text = it.value().toString();
            if (!text.isEmpty()) {
                translator->m_Strings.insert(it.key().toUtf8(), text);
            }
        }
        qInfo() << "Language:" << code << "from" << files.value(code) << translator->m_Strings.size() << "texts";
    }
    else {
        qInfo() << "Language: en";
    }

    bool changed = code != s_Current;

    // The old one is not deleted: another thread may be in the middle of a lookup
    if (s_Translator != nullptr) {
        QCoreApplication::removeTranslator(s_Translator);
    }
    s_Translator = translator;
    if (translator != nullptr) {
        QCoreApplication::installTranslator(translator);
    }
    s_Current = code;
    return changed;
}

QString BoxoLang::translate(const char*, const char* sourceText, const char* disambiguation, int) const
{
    if (sourceText == nullptr) {
        return QString();
    }

    // The same English text sometimes needs two translations. Such a text is
    // marked in the code with a note, and its key is "text|note".
    if (disambiguation != nullptr && disambiguation[0] != 0) {
        auto it = m_Strings.constFind(QByteArray(sourceText) + '|' + disambiguation);
        if (it != m_Strings.constEnd()) {
            return it.value();
        }
    }

    auto it = m_Strings.constFind(QByteArray(sourceText));
    return it != m_Strings.constEnd() ? it.value() : QString();
}
