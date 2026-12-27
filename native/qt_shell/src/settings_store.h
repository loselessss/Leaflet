#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

struct ReadingPosition {
    int page = 0;
    double zoom = 1.0;
    double scrollX = 0.0;
    double scrollY = 0.0;
    bool twoPage = false;
    int rotation = 0;
    bool valid = false;
};

struct SessionTabState {
    QString path;
    ReadingPosition view;
    QString sidebarMode;
};

struct SessionState {
    QVector<SessionTabState> tabs;
    int activeIndex = -1;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool hasGeometry = false;
    bool maximized = false;
};

class SettingsStore {
public:
    SettingsStore();

    QStringList recentFiles() const;
    void pushRecent(const QString& path);
    void removeRecent(const QString& path);

    QStringList favorites() const;
    bool isFavorite(const QString& path) const;
    bool toggleFavorite(const QString& path);
    void setFavorites(const QStringList& paths);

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

    bool annotationSidecarAutosave() const;
    void setAnnotationSidecarAutosave(bool enabled);

    QString printDuplexMode() const;
    void setPrintDuplexMode(const QString& mode);

    ReadingPosition readingPosition(const QString& path) const;
    void saveReadingPosition(const QString& path, const ReadingPosition& pos) const;

    SessionState loadSession() const;
    void saveSession(const SessionState& state) const;
    SessionState takeUpdateSession() const;
    void writeUpdateSession(const SessionState& state) const;

    qint64 lastUpdateCheckEpoch() const;
    void setLastUpdateCheckEpoch(qint64 epochSecs) const;

    QString homePreviewCacheDir() const;
    QString sceneCacheDbPath() const;

    static bool isSystemDarkTheme();

private:
    QString settingsPath() const;
    QString positionsPath() const;
    QString sessionPath() const;
    QString updateSessionPath() const;
    QString localDataDir() const;
    QJsonObject load() const;
    void save(const QJsonObject& obj) const;
    bool isTemporaryFile(const QString& path) const;

    static QString normalizePathKey(const QString& path);
};
