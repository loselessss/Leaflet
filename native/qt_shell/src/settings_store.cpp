#include "settings_store.h"
#include <QCoreApplication>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>

namespace {

constexpr int kMaxRecent = 30;

QStringList tempRoots() {
    QStringList roots;
    const auto addRoot = [&roots](const QString& candidate) {
        if (candidate.isEmpty()) return;
        QString cleaned = QDir::cleanPath(QFileInfo(candidate).absoluteFilePath()).toLower();
        while (cleaned.endsWith('/')) cleaned.chop(1);
        if (!cleaned.isEmpty() && !roots.contains(cleaned)) {
            roots.append(cleaned);
        }
    };
    addRoot(QDir::tempPath());
    addRoot(qEnvironmentVariable("TEMP"));
    addRoot(qEnvironmentVariable("TMP"));
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    if (!localApp.isEmpty()) {
        addRoot(localApp + QStringLiteral("/Temp"));
        addRoot(localApp + QStringLiteral("/Microsoft/Windows/INetCache"));
        addRoot(localApp + QStringLiteral("/Microsoft/Windows/Temporary Internet Files"));
    }
    const QString winDir = qEnvironmentVariable("WINDIR");
    if (!winDir.isEmpty()) {
        addRoot(winDir + QStringLiteral("/Temp"));
    }
    return roots;
}

QStringList arrayToStrings(const QJsonValue& val) {
    QStringList out;
    if (!val.isArray()) return out;
    const QJsonArray arr = val.toArray();
    for (const QJsonValue& item : arr) {
        if (item.isString()) {
            out.append(item.toString());
        }
    }
    return out;
}

QJsonArray stringsToArray(const QStringList& list) {
    QJsonArray arr;
    for (const QString& s : list) {
        arr.append(s);
    }
    return arr;
}

} // namespace

SettingsStore::SettingsStore() = default;

QString SettingsStore::settingsPath() const {
    if (QCoreApplication::arguments().contains("--smoke") && qEnvironmentVariableIsSet("LEAFLET_SMOKE_SETTINGS"))
        return qEnvironmentVariable("LEAFLET_SMOKE_SETTINGS");
    if (QCoreApplication::arguments().contains("--embedded")) return {};
    return QDir(QDir::homePath()).filePath(QStringLiteral(".spdf.json"));
}

QString SettingsStore::normalizePathKey(const QString& path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toLower();
}

bool SettingsStore::isTemporaryFile(const QString& path) const {
    const QString key = normalizePathKey(path);
    const QStringList roots = tempRoots();
    for (const QString& root : roots) {
        if (key == root || key.startsWith(root + QLatin1Char('/'))) {
            return true;
        }
    }
    return false;
}

QJsonObject SettingsStore::load() const {
    if (settingsPath().isEmpty()) return {};
    QFile file(settingsPath());
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return {};
    }
    return doc.object();
}

void SettingsStore::save(const QJsonObject& obj) const {
    if (settingsPath().isEmpty()) return;
    QSaveFile file(settingsPath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return;
    }
    file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    file.commit();
}

QStringList SettingsStore::recentFiles() const {
    const QStringList raw = arrayToStrings(load().value(QStringLiteral("recent")));
    QStringList filtered;
    for (const QString& p : raw) {
        if (!p.isEmpty() && !isTemporaryFile(p)) {
            filtered.append(p);
            if (filtered.size() >= kMaxRecent) break;
        }
    }
    return filtered;
}

void SettingsStore::pushRecent(const QString& path) {
    const QString absPath = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (absPath.isEmpty() || isTemporaryFile(absPath)) {
        return;
    }
    QJsonObject obj = load();
    const QStringList existing = arrayToStrings(obj.value(QStringLiteral("recent")));
    const QString targetKey = normalizePathKey(absPath);

    QStringList updated;
    updated.append(absPath);
    for (const QString& p : existing) {
        if (!p.isEmpty() && !isTemporaryFile(p) && normalizePathKey(p) != targetKey) {
            updated.append(p);
            if (updated.size() >= kMaxRecent) break;
        }
    }
    obj.insert(QStringLiteral("recent"), stringsToArray(updated));
    save(obj);
}

void SettingsStore::removeRecent(const QString& path) {
    QJsonObject obj = load();
    const QString targetKey = normalizePathKey(path);
    const QStringList existing = arrayToStrings(obj.value(QStringLiteral("recent")));
    QStringList updated;
    for (const QString& p : existing) {
        if (normalizePathKey(p) != targetKey) {
            updated.append(p);
        }
    }
    obj.insert(QStringLiteral("recent"), stringsToArray(updated));
    save(obj);
}

QStringList SettingsStore::favorites() const {
    return arrayToStrings(load().value(QStringLiteral("favorites")));
}

bool SettingsStore::isFavorite(const QString& path) const {
    const QString targetKey = normalizePathKey(path);
    const QStringList favs = favorites();
    for (const QString& p : favs) {
        if (normalizePathKey(p) == targetKey) {
            return true;
        }
    }
    return false;
}

bool SettingsStore::toggleFavorite(const QString& path) {
    const QString absPath = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const QString targetKey = normalizePathKey(absPath);
    QJsonObject obj = load();
    const QStringList existing = arrayToStrings(obj.value(QStringLiteral("favorites")));
    QStringList updated;
    bool removed = false;
    for (const QString& p : existing) {
        if (normalizePathKey(p) == targetKey) {
            removed = true;
        } else {
            updated.append(p);
        }
    }
    if (!removed) {
        updated.append(absPath);
    }
    obj.insert(QStringLiteral("favorites"), stringsToArray(updated));
    save(obj);
    return !removed;
}

QString SettingsStore::themeMode() const {
    const QString v = load().value(QStringLiteral("theme_mode")).toString(QStringLiteral("system")).toLower();
    if (v == QStringLiteral("light") || v == QStringLiteral("dark") || v == QStringLiteral("system")) {
        return v;
    }
    return QStringLiteral("system");
}

void SettingsStore::setThemeMode(const QString& mode) {
    const QString v = mode.toLower();
    if (v != QStringLiteral("light") && v != QStringLiteral("dark") && v != QStringLiteral("system")) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("theme_mode"), v);
    save(obj);
}

bool SettingsStore::documentNight() const {
    const QJsonValue val = load().value(QStringLiteral("document_night"));
    return val.isBool() ? val.toBool() : true;
}

void SettingsStore::setDocumentNight(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("document_night"), enabled);
    save(obj);
}

QString SettingsStore::sidebarMode() const {
    const QString v = load().value(QStringLiteral("sidebar_mode")).toString(QStringLiteral("thumbnails")).toLower();
    if (v == QStringLiteral("none") || v == QStringLiteral("thumbnails") || v == QStringLiteral("bookmarks")) {
        return v;
    }
    return QStringLiteral("thumbnails");
}

void SettingsStore::setSidebarMode(const QString& mode) {
    const QString v = mode.toLower();
    if (v != QStringLiteral("none") && v != QStringLiteral("thumbnails") && v != QStringLiteral("bookmarks")) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("sidebar_mode"), v);
    save(obj);
}

QString SettingsStore::displayColor() const {
    const auto mode = load().value("display_color").toString();
    return mode=="rgb" || mode=="cmyk" ? mode : QStringLiteral("auto");
}

void SettingsStore::setDisplayColor(const QString& mode) {
    if (mode!="rgb" && mode!="cmyk" && mode!="auto") return;
    auto obj=load();
    obj.insert("display_color",mode);
    save(obj);
}

QString SettingsStore::renderBackend() const {
    const QString env = qEnvironmentVariable("LEAFLET_RENDER_BACKEND").toLower();
    if (env == QStringLiteral("auto") || env == QStringLiteral("gpu") || env == QStringLiteral("cpu")) {
        return env;
    }
    const QString v = load().value(QStringLiteral("render_backend")).toString(QStringLiteral("auto")).toLower();
    if (v == QStringLiteral("auto") || v == QStringLiteral("gpu") || v == QStringLiteral("cpu")) {
        return v;
    }
    return QStringLiteral("auto");
}

void SettingsStore::setRenderBackend(const QString& mode) {
    const QString v = mode.toLower();
    if (v != QStringLiteral("auto") && v != QStringLiteral("gpu") && v != QStringLiteral("cpu")) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("render_backend"), v);
    save(obj);
}

bool SettingsStore::renderDiagnostics() const {
    return load().value(QStringLiteral("render_diagnostics")).toBool(false);
}

void SettingsStore::setRenderDiagnostics(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("render_diagnostics"), enabled);
    save(obj);
}

QString SettingsStore::tabBadgeMode() const {
    const QString v = load().value(QStringLiteral("tab_badge_mode")).toString(QStringLiteral("color_device")).toLower();
    if (v == QStringLiteral("color_device") || v == QStringLiteral("color") ||
        v == QStringLiteral("device") || v == QStringLiteral("mode_device") ||
        v == QStringLiteral("none")) {
        return v;
    }
    return QStringLiteral("color_device");
}

void SettingsStore::setTabBadgeMode(const QString& mode) {
    const QString v = mode.toLower();
    if (v != QStringLiteral("color_device") && v != QStringLiteral("color") &&
        v != QStringLiteral("device") && v != QStringLiteral("mode_device") &&
        v != QStringLiteral("none")) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("tab_badge_mode"), v);
    save(obj);
}

int SettingsStore::thumbnailWidth() const {
    const int w = load().value(QStringLiteral("thumbnail_width")).toInt(190);
    return (w >= 130 && w <= 360) ? w : 190;
}

void SettingsStore::setThumbnailWidth(int width) {
    const int clamped = (width < 130) ? 130 : ((width > 360) ? 360 : width);
    QJsonObject obj = load();
    obj.insert(QStringLiteral("thumbnail_width"), clamped);
    save(obj);
}

QString SettingsStore::pageScrollMode() const {
    const QString v = load().value(QStringLiteral("page_scroll_mode")).toString(QStringLiteral("continuous")).toLower();
    return (v == QStringLiteral("single")) ? QStringLiteral("single") : QStringLiteral("continuous");
}

void SettingsStore::setPageScrollMode(const QString& mode) {
    const QString normalized = (mode.toLower() == QStringLiteral("single"))
                                   ? QStringLiteral("single")
                                   : QStringLiteral("continuous");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("page_scroll_mode"), normalized);
    save(obj);
}

int SettingsStore::renderCacheMb() const {
    const int v = load().value(QStringLiteral("render_cache_mb")).toInt(0);
    if (v == 0 || v == 256 || v == 512 || v == 1024 || v == 2048) {
        return v;
    }
    return 0;
}

void SettingsStore::setRenderCacheMb(int mb) {
    if (mb != 0 && mb != 256 && mb != 512 && mb != 1024 && mb != 2048) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("render_cache_mb"), mb);
    save(obj);
}

int SettingsStore::diskCacheMb() const {
    const int v = load().value(QStringLiteral("disk_cache_mb")).toInt(1024);
    if (v == 0 || v == 50 || v == 100 || v == 250 || v == 500 || v == 1024 || v == 2048) {
        return v;
    }
    return 1024;
}

void SettingsStore::setDiskCacheMb(int mb) {
    if (mb != 0 && mb != 50 && mb != 100 && mb != 250 && mb != 500 && mb != 1024 && mb != 2048) {
        return;
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("disk_cache_mb"), mb);
    save(obj);
}

QString SettingsStore::startupWorkspace() const {
    const QString v = load().value(QStringLiteral("startup_workspace")).toString(QStringLiteral("reader")).toLower();
    return (v == QStringLiteral("editor")) ? QStringLiteral("editor") : QStringLiteral("reader");
}

void SettingsStore::setStartupWorkspace(const QString& mode) {
    const QString normalized = (mode.toLower() == QStringLiteral("editor"))
                                   ? QStringLiteral("editor")
                                   : QStringLiteral("reader");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("startup_workspace"), normalized);
    save(obj);
}

QString SettingsStore::uiLanguage() const {
    const QString v = load().value(QStringLiteral("ui_language")).toString(QStringLiteral("en")).toLower();
    return (v == QStringLiteral("ko")) ? QStringLiteral("ko") : QStringLiteral("en");
}

void SettingsStore::setUiLanguage(const QString& lang) {
    const QString normalized = (lang.toLower() == QStringLiteral("ko"))
                                   ? QStringLiteral("ko")
                                   : QStringLiteral("en");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("ui_language"), normalized);
    save(obj);
}

bool SettingsStore::silentInstallEnabled() const {
    return load().value(QStringLiteral("silent_install")).toBool(false);
}

void SettingsStore::setSilentInstallEnabled(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("silent_install"), enabled);
    save(obj);
}

QString SettingsStore::printDuplexMode() const {
    const QString v = load().value(QStringLiteral("print_duplex_mode")).toString(QStringLiteral("simplex")).toLower();
    if (v == QStringLiteral("long") || v == QStringLiteral("short")) {
        return v;
    }
    return QStringLiteral("simplex");
}

void SettingsStore::setPrintDuplexMode(const QString& mode) {
    const QString v = mode.toLower();
    const QString normalized = (v == QStringLiteral("long") || v == QStringLiteral("short"))
                                   ? v
                                   : QStringLiteral("simplex");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("print_duplex_mode"), normalized);
    save(obj);
}

bool SettingsStore::isSystemDarkTheme() {
    QSettings reg(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
        QSettings::NativeFormat
    );
    return reg.value(QStringLiteral("AppsUseLightTheme"), 1).toInt() == 0;
}
