#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTranslator>

inline QString trKo(const char* text) {
    return QCoreApplication::translate("LeafletKorean", text);
}

inline QString trKo(const QString& text) {
    return QCoreApplication::translate("LeafletKorean", text.toUtf8().constData());
}

inline void installLeafletWorkerTranslator(QCoreApplication& app, QTranslator& translator) {
    const QString uiLang = qEnvironmentVariable("SPDF_UI_LANGUAGE")
                               .trimmed()
                               .toLower()
                               .replace(QLatin1Char('_'), QLatin1Char('-'))
                               .section(QLatin1Char('-'), 0, 0);
    if (uiLang != QStringLiteral("en")) {
        return;
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        appDir + QStringLiteral("/pdfeditor/catalogs/leaflet_en.qm"),
        appDir + QStringLiteral("/_internal/pdfeditor/catalogs/leaflet_en.qm"),
        QDir(appDir).filePath(QStringLiteral("../_internal/pdfeditor/catalogs/leaflet_en.qm")),
        QDir(appDir).filePath(QStringLiteral("../pdfeditor/catalogs/leaflet_en.qm")),
        QDir(appDir).filePath(QStringLiteral("../../pdfeditor/catalogs/leaflet_en.qm")),
        QDir(appDir).filePath(QStringLiteral("../../../pdfeditor/catalogs/leaflet_en.qm")),
        QDir(appDir).filePath(QStringLiteral("../../../../pdfeditor/catalogs/leaflet_en.qm")),
    };
    for (const QString& path : candidates) {
        if (QFileInfo::exists(path) && translator.load(path)) {
            app.installTranslator(&translator);
            return;
        }
    }
}
