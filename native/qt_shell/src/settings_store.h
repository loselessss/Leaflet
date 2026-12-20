#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

class SettingsStore {
public:
    SettingsStore();

    QStringList recentFiles() const;
    void pushRecent(const QString& path);
    void removeRecent(const QString& path);

    QStringList favorites() const;
    bool isFavorite(const QString& path) const;
    bool toggleFavorite(const QString& path);

    QString themeMode() const;
    void setThemeMode(const QString& mode);

    bool documentNight() const;
    void setDocumentNight(bool enabled);

    QString sidebarMode() const;
    void setSidebarMode(const QString& mode);

    QString displayColor() const;
    void setDisplayColor(const QString& mode);
    QString renderBackend() const;
    void setRenderBackend(const QString& mode);

    bool renderDiagnostics() const;
    void setRenderDiagnostics(bool enabled);

    QString tabBadgeMode() const;
    void setTabBadgeMode(const QString& mode);

    int thumbnailWidth() const;
    void setThumbnailWidth(int width);

    QString pageScrollMode() const;
    void setPageScrollMode(const QString& mode);

    int renderCacheMb() const;
    void setRenderCacheMb(int mb);

    int diskCacheMb() const;
    void setDiskCacheMb(int mb);

    QString startupWorkspace() const;
    void setStartupWorkspace(const QString& mode);

    QString uiLanguage() const;
    void setUiLanguage(const QString& lang);

    bool silentInstallEnabled() const;
    void setSilentInstallEnabled(bool enabled);

    QString printDuplexMode() const;
    void setPrintDuplexMode(const QString& mode);

    static bool isSystemDarkTheme();

private:
    QString settingsPath() const;
    QJsonObject load() const;
    void save(const QJsonObject& obj) const;
    bool isTemporaryFile(const QString& path) const;

    static QString normalizePathKey(const QString& path);
};
