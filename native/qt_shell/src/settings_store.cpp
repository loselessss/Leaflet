#include "settings_store.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <algorithm>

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
    const QStringList args = QCoreApplication::arguments();
    if (args.contains(QStringLiteral("--embedded"))) return {};
    if ((args.contains(QStringLiteral("--smoke")) ||
         args.contains(QStringLiteral("--smoke-parity")) ||
         args.contains(QStringLiteral("--self-test"))) &&
        qEnvironmentVariableIsSet("LEAFLET_SMOKE_SETTINGS")) {
        return qEnvironmentVariable("LEAFLET_SMOKE_SETTINGS");
    }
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

void SettingsStore::setFavorites(const QStringList& paths) {
    QStringList cleaned;
    QSet<QString> seen;
    for (const QString& p : paths) {
        if (p.isEmpty()) continue;
        const QString absPath = QDir::toNativeSeparators(QFileInfo(p).absoluteFilePath());
        const QString key = normalizePathKey(absPath);
        if (seen.contains(key)) continue;
        seen.insert(key);
        cleaned.append(absPath);
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("favorites"), stringsToArray(cleaned));
    save(obj);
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
    if (v == QStringLiteral("none") || v == QStringLiteral("thumbnails") ||
        v == QStringLiteral("bookmarks") || v == QStringLiteral("pages") ||
        v == QStringLiteral("annotations")) {
        return v;
    }
    return QStringLiteral("thumbnails");
}

void SettingsStore::setSidebarMode(const QString& mode) {
    const QString v = mode.toLower();
    if (v != QStringLiteral("none") && v != QStringLiteral("thumbnails") &&
        v != QStringLiteral("bookmarks") && v != QStringLiteral("pages") &&
        v != QStringLiteral("annotations")) {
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
    if (v == 0 || v == 50 || v == 100 || v == 250 || v == 256 || v == 500 || v == 512 || v == 1024 || v == 2048) {
        return v;
    }
    return 1024;
}

void SettingsStore::setDiskCacheMb(int mb) {
    if (mb != 0 && mb != 50 && mb != 100 && mb != 250 && mb != 256 && mb != 500 && mb != 512 && mb != 1024 && mb != 2048) {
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

QString SettingsStore::sessionRestoreMode() const {
    const QString v = load().value(QStringLiteral("session_restore_mode")).toString(QStringLiteral("ask")).toLower();
    if (v == QStringLiteral("ask") || v == QStringLiteral("auto") || v == QStringLiteral("off")) {
        return v;
    }
    return QStringLiteral("ask");
}

void SettingsStore::setSessionRestoreMode(const QString& mode) {
    const QString lower = mode.toLower();
    const QString normalized = (lower == QStringLiteral("auto") || lower == QStringLiteral("off"))
                                   ? lower
                                   : QStringLiteral("ask");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("session_restore_mode"), normalized);
    save(obj);
}

QString normalizeUiLangToken(const QString& raw) {
    QString norm = raw.trimmed().toLower();
    norm.replace(QLatin1Char('_'), QLatin1Char('-'));
    const QString token = norm.section(QLatin1Char('-'), 0, 0);
    if (token == QLatin1String("ko") || token == QLatin1String("en")) {
        return token;
    }
    return {};
}

QString SettingsStore::uiLanguage() const {
    const QJsonObject obj = load();
    if (obj.contains(QStringLiteral("ui_language"))) {
        const QString v = normalizeUiLangToken(obj.value(QStringLiteral("ui_language")).toString());
        return (v == QStringLiteral("ko")) ? QStringLiteral("ko") : QStringLiteral("en");
    }
    for (const QString& key : {
             QStringLiteral("HKEY_CURRENT_USER\\Software\\sPDF"),
             QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\sPDF"),
             QStringLiteral("HKEY_CURRENT_USER\\Software\\Leaflet"),
         }) {
        QSettings reg(key, QSettings::NativeFormat);
        const QString regLang = normalizeUiLangToken(reg.value(QStringLiteral("UILanguage")).toString());
        if (!regLang.isEmpty()) {
            return regLang;
        }
    }
    return (QLocale::system().language() == QLocale::Korean)
               ? QStringLiteral("ko")
               : QStringLiteral("en");
}

void SettingsStore::setUiLanguage(const QString& lang) {
    const QString normalized = (normalizeUiLangToken(lang) == QStringLiteral("ko"))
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

bool SettingsStore::annotationSidecarAutosave() const {
    return load().value(QStringLiteral("annotation_sidecar_autosave")).toBool(false);
}

void SettingsStore::setAnnotationSidecarAutosave(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("annotation_sidecar_autosave"), enabled);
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

namespace {

QString normalizeDisplayAspectRatio(const QString& raw) {
    const QString v = raw.trimmed().toLower();
    static const QStringList kAllowed = {
        QStringLiteral("auto"), QStringLiteral("16:9"), QStringLiteral("16:10"),
        QStringLiteral("21:9"), QStringLiteral("32:9"), QStringLiteral("3:2"),
        QStringLiteral("4:3"),
    };
    return kAllowed.contains(v) ? v : QStringLiteral("auto");
}

} // namespace

QHash<QString, DisplayCalibration> SettingsStore::displayCalibrations() const {
    QHash<QString, DisplayCalibration> out;
    const QJsonValue val = load().value(QStringLiteral("display_calibrations"));
    if (!val.isObject()) return out;
    const QJsonObject root = val.toObject();
    for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject item = it.value().toObject();
        const bool manual = item.value(QStringLiteral("manual")).toBool(false);
        const double diag = item.value(QStringLiteral("diagonal_inches")).toDouble(0.0);
        if (!manual || diag < 6.0) continue;
        DisplayCalibration cal;
        cal.manual = true;
        cal.diagonalInches = std::clamp(diag, 6.0, 120.0);
        cal.aspectRatio = normalizeDisplayAspectRatio(
            item.value(QStringLiteral("aspect_ratio")).toString(QStringLiteral("auto")));
        out.insert(it.key(), cal);
    }
    return out;
}

void SettingsStore::setDisplayCalibrations(const QHash<QString, DisplayCalibration>& map) {
    QJsonObject obj = load();
    QJsonObject root;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        const DisplayCalibration& cal = it.value();
        if (it.key().trimmed().isEmpty() || !cal.manual || cal.diagonalInches < 6.0) continue;
        QJsonObject item;
        item.insert(QStringLiteral("manual"), true);
        item.insert(QStringLiteral("diagonal_inches"), std::clamp(cal.diagonalInches, 6.0, 120.0));
        item.insert(QStringLiteral("aspect_ratio"), normalizeDisplayAspectRatio(cal.aspectRatio));
        root.insert(it.key(), item);
    }
    if (root.isEmpty()) {
        obj.remove(QStringLiteral("display_calibrations"));
    } else {
        obj.insert(QStringLiteral("display_calibrations"), root);
    }
    save(obj);
}

bool SettingsStore::showRulers() const {
    return load().value(QStringLiteral("show_rulers")).toBool(false);
}

void SettingsStore::setShowRulers(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("show_rulers"), enabled);
    save(obj);
}

bool SettingsStore::showGrid() const {
    return load().value(QStringLiteral("show_grid")).toBool(false);
}

void SettingsStore::setShowGrid(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("show_grid"), enabled);
    save(obj);
}

bool SettingsStore::isSystemDarkTheme() {
    QSettings reg(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
        QSettings::NativeFormat
    );
    return reg.value(QStringLiteral("AppsUseLightTheme"), 1).toInt() == 0;
}

QString SettingsStore::localDataDir() const {
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    const QString base = localApp.isEmpty() ? QDir::homePath() : localApp;
    return QDir(base).filePath(QStringLiteral("sPDF"));
}

QString SettingsStore::positionsPath() const {
    const QString sp = settingsPath();
    if (sp.isEmpty()) return {};
    return sp + QStringLiteral(".positions.json");
}

QString SettingsStore::sessionPath() const {
    const QString sp = settingsPath();
    if (sp.isEmpty()) return {};
    return sp + QStringLiteral(".session.json");
}

QString SettingsStore::updateSessionPath() const {
    if (settingsPath().isEmpty()) return {};
    return QDir(localDataDir()).filePath(QStringLiteral("update-sessions/qt-handoff.json"));
}

QString SettingsStore::homePreviewCacheDir() const {
    if (settingsPath().isEmpty()) return {};
    return QDir(localDataDir()).filePath(QStringLiteral("home-previews"));
}

QString SettingsStore::sceneCacheDbPath() const {
    if (settingsPath().isEmpty()) return {};
    return QDir(localDataDir()).filePath(QStringLiteral("scene-cache.sqlite3"));
}

namespace {

QJsonObject readingPosToJson(const ReadingPosition& p) {
    QJsonObject obj;
    obj.insert(QStringLiteral("page"), p.page);
    obj.insert(QStringLiteral("zoom"), p.zoom);
    obj.insert(QStringLiteral("scroll_x"), p.scrollX);
    obj.insert(QStringLiteral("scroll_y"), p.scrollY);
    obj.insert(QStringLiteral("two_page"), p.twoPage);
    obj.insert(QStringLiteral("rotation"), p.rotation);
    obj.insert(QStringLiteral("updated_ms"), QDateTime::currentMSecsSinceEpoch());
    return obj;
}

ReadingPosition readingPosFromJson(const QJsonObject& obj) {
    ReadingPosition p;
    if (obj.isEmpty()) return p;
    p.page = std::max(0, obj.value(QStringLiteral("page")).toInt(0));
    const double z = obj.value(QStringLiteral("zoom")).toDouble(1.0);
    p.zoom = (z >= 0.25 && z <= 32.0) ? z : 1.0;
    p.scrollX = std::max(0.0, obj.value(QStringLiteral("scroll_x")).toDouble(0.0));
    p.scrollY = std::max(0.0, obj.value(QStringLiteral("scroll_y")).toDouble(0.0));
    p.twoPage = obj.value(QStringLiteral("two_page")).toBool(false);
    const int rot = obj.value(QStringLiteral("rotation")).toInt(0) % 360;
    p.rotation = (rot < 0) ? (rot + 360) : rot;
    p.rotation = (p.rotation / 90) * 90;
    p.valid = true;
    return p;
}

QJsonObject sessionToJson(const SessionState& state) {
    QJsonArray tabs;
    for (const SessionTabState& t : state.tabs) {
        if (t.path.isEmpty()) continue;
        QJsonObject entry;
        entry.insert(QStringLiteral("path"), t.path);
        entry.insert(QStringLiteral("sidebar_mode"), t.sidebarMode);
        if (t.view.valid) {
            entry.insert(QStringLiteral("view"), readingPosToJson(t.view));
        }
        tabs.append(entry);
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("tabs"), tabs);
    obj.insert(QStringLiteral("active_index"), state.activeIndex);
    obj.insert(QStringLiteral("maximized"), state.maximized);
    obj.insert(QStringLiteral("clean_shutdown"), state.cleanShutdown);
    if (state.hasGeometry) {
        QJsonObject geom;
        geom.insert(QStringLiteral("x"), state.x);
        geom.insert(QStringLiteral("y"), state.y);
        geom.insert(QStringLiteral("width"), state.width);
        geom.insert(QStringLiteral("height"), state.height);
        obj.insert(QStringLiteral("geometry"), geom);
    }
    return obj;
}

SessionState sessionFromJson(const QJsonObject& obj) {
    SessionState state;
    if (obj.isEmpty()) return state;
    state.activeIndex = obj.value(QStringLiteral("active_index")).toInt(-1);
    state.maximized = obj.value(QStringLiteral("maximized")).toBool(false);
    state.cleanShutdown = obj.value(QStringLiteral("clean_shutdown")).toBool(false);
    const QJsonValue geomVal = obj.value(QStringLiteral("geometry"));
    if (geomVal.isObject()) {
        const QJsonObject g = geomVal.toObject();
        const int w = g.value(QStringLiteral("width")).toInt(0);
        const int h = g.value(QStringLiteral("height")).toInt(0);
        if (w >= 400 && h >= 300) {
            state.x = g.value(QStringLiteral("x")).toInt(0);
            state.y = g.value(QStringLiteral("y")).toInt(0);
            state.width = w;
            state.height = h;
            state.hasGeometry = true;
        }
    }
    const QJsonArray arr = obj.value(QStringLiteral("tabs")).toArray();
    for (const QJsonValue& item : arr) {
        if (!item.isObject()) continue;
        const QJsonObject t = item.toObject();
        const QString path = t.value(QStringLiteral("path")).toString();
        if (path.isEmpty()) continue;
        SessionTabState ts;
        ts.path = path;
        ts.sidebarMode = t.value(QStringLiteral("sidebar_mode")).toString();
        const QJsonValue v = t.value(QStringLiteral("view"));
        if (v.isObject()) {
            ts.view = readingPosFromJson(v.toObject());
        }
        state.tabs.append(ts);
    }
    return state;
}

QJsonObject loadJsonObjectFile(const QString& path) {
    if (path.isEmpty()) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    return doc.isObject() ? doc.object() : QJsonObject();
}

void saveJsonObjectFile(const QString& path, const QJsonObject& obj) {
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    file.commit();
}

} // namespace

ReadingPosition SettingsStore::readingPosition(const QString& path) const {
    const QString pp = positionsPath();
    if (pp.isEmpty() || path.isEmpty()) return {};
    const QJsonObject all = loadJsonObjectFile(pp);
    const QJsonValue val = all.value(normalizePathKey(path));
    return val.isObject() ? readingPosFromJson(val.toObject()) : ReadingPosition{};
}

void SettingsStore::saveReadingPosition(const QString& path, const ReadingPosition& pos) const {
    const QString pp = positionsPath();
    if (pp.isEmpty() || path.isEmpty() || !pos.valid || isTemporaryFile(path)) return;
    QJsonObject all = loadJsonObjectFile(pp);
    all.insert(normalizePathKey(path), readingPosToJson(pos));
    constexpr int kMaxPositions = 100;
    if (all.size() > kMaxPositions) {
        struct Entry { QString key; qint64 ts; };
        QVector<Entry> entries;
        entries.reserve(all.size());
        for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
            entries.append(Entry{
                it.key(),
                it.value().toObject().value(QStringLiteral("updated_ms")).toInteger(0)
            });
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return a.ts < b.ts;
        });
        const int removeCount = all.size() - kMaxPositions;
        for (int i = 0; i < removeCount; ++i) {
            all.remove(entries[i].key);
        }
    }
    saveJsonObjectFile(pp, all);
}

SessionState SettingsStore::loadSession() const {
    return sessionFromJson(loadJsonObjectFile(sessionPath()));
}

void SettingsStore::saveSession(const SessionState& state) const {
    const QString sp = sessionPath();
    if (sp.isEmpty()) return;
    saveJsonObjectFile(sp, sessionToJson(state));
}

SessionState SettingsStore::takeUpdateSession() const {
    const QString up = updateSessionPath();
    if (up.isEmpty() || !QFileInfo::exists(up)) return {};
    const SessionState state = sessionFromJson(loadJsonObjectFile(up));
    QFile::remove(up);
    return state;
}

void SettingsStore::writeUpdateSession(const SessionState& state) const {
    const QString up = updateSessionPath();
    if (up.isEmpty()) return;
    saveJsonObjectFile(up, sessionToJson(state));
}

qint64 SettingsStore::lastUpdateCheckEpoch() const {
    return load().value(QStringLiteral("last_update_check")).toInteger(0);
}

void SettingsStore::setLastUpdateCheckEpoch(qint64 epochSecs) const {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("last_update_check"), epochSecs);
    save(obj);
}

double SettingsStore::epubFontSize() const {
    const double v = load().value(QStringLiteral("epub_font_size")).toDouble(13.0);
    return std::clamp(v, 9.0, 28.0);
}

void SettingsStore::setEpubFontSize(double pt) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("epub_font_size"), std::clamp(pt, 9.0, 28.0));
    save(obj);
}

int SettingsStore::epubMarginPt() const {
    const int v = load().value(QStringLiteral("epub_margin_pt")).toInt(36);
    if (v == 18 || v == 36 || v == 64) return v;
    return 36;
}

void SettingsStore::setEpubMarginPt(int pt) {
    const int clamped = (pt == 18 || pt == 36 || pt == 64) ? pt : 36;
    QJsonObject obj = load();
    obj.insert(QStringLiteral("epub_margin_pt"), clamped);
    save(obj);
}

QString SettingsStore::epubTheme() const {
    const QString v = load().value(QStringLiteral("epub_theme")).toString(QStringLiteral("auto")).toLower();
    if (v == QLatin1String("light") || v == QLatin1String("sepia") || v == QLatin1String("dark")) {
        return v;
    }
    return QStringLiteral("auto");
}

void SettingsStore::setEpubTheme(const QString& theme) {
    const QString v = theme.toLower();
    const QString valid = (v == QLatin1String("light") || v == QLatin1String("sepia") || v == QLatin1String("dark"))
                              ? v
                              : QStringLiteral("auto");
    QJsonObject obj = load();
    obj.insert(QStringLiteral("epub_theme"), valid);
    save(obj);
}

bool SettingsStore::epubAutoReflow() const {
    return load().value(QStringLiteral("epub_auto_reflow")).toBool(true);
}

void SettingsStore::setEpubAutoReflow(bool enabled) {
    QJsonObject obj = load();
    obj.insert(QStringLiteral("epub_auto_reflow"), enabled);
    save(obj);
}

QVector<PdfOutlineItem> SettingsStore::epubBookmarks(const QString& path) const {
    QVector<PdfOutlineItem> out;
    if (path.isEmpty()) return out;
    const QJsonObject all = load().value(QStringLiteral("epub_bookmarks")).toObject();
    const QJsonArray arr = all.value(normalizePathKey(path)).toArray();
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString title = o.value(QStringLiteral("title")).toString().trimmed();
        const int page = o.value(QStringLiteral("page")).toInt(-1);
        if (title.isEmpty() || page < 0) continue;
        PdfOutlineItem item;
        item.level = std::max(1, o.value(QStringLiteral("level")).toInt(1));
        item.title = title;
        item.page = page;
        out.append(item);
    }
    return out;
}

void SettingsStore::setEpubBookmarks(const QString& path, const QVector<PdfOutlineItem>& items) const {
    if (path.isEmpty() || isTemporaryFile(path)) return;
    QJsonObject root = load();
    QJsonObject all = root.value(QStringLiteral("epub_bookmarks")).toObject();
    const QString key = normalizePathKey(path);
    if (items.isEmpty()) {
        all.remove(key);
    } else {
        QJsonArray arr;
        for (const PdfOutlineItem& item : items) {
            if (item.title.trimmed().isEmpty() || item.page < 0) continue;
            arr.append(QJsonObject{
                {QStringLiteral("level"), std::max(1, item.level)},
                {QStringLiteral("title"), item.title.trimmed()},
                {QStringLiteral("page"), item.page},
            });
        }
        if (arr.isEmpty()) all.remove(key);
        else all.insert(key, arr);
    }
    root.insert(QStringLiteral("epub_bookmarks"), all);
    save(root);
}

QStringList SettingsStore::hiddenRibbonItems() const {
    return arrayToStrings(load().value(QStringLiteral("hidden_ribbon_items")));
}

void SettingsStore::setHiddenRibbonItems(const QStringList& ids) {
    QStringList cleaned;
    QSet<QString> seen;
    for (const QString& raw : ids) {
        const QString id = raw.trimmed();
        if (id.isEmpty() || seen.contains(id)) continue;
        seen.insert(id);
        cleaned.append(id);
    }
    QJsonObject obj = load();
    obj.insert(QStringLiteral("hidden_ribbon_items"), stringsToArray(cleaned));
    save(obj);
}

namespace {

QString normalizeAnnotStyleKind(const QString& raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("arrow")) return QStringLiteral("line");
    if (k == QLatin1String("rect")) return QStringLiteral("square");
    if (k == QLatin1String("circle")) return QStringLiteral("square");
    if (k == QLatin1String("squiggly")) return QStringLiteral("underline");
    if (k == QLatin1String("highlight") || k == QLatin1String("underline") ||
        k == QLatin1String("strikeout") || k == QLatin1String("note") ||
        k == QLatin1String("square") || k == QLatin1String("line") ||
        k == QLatin1String("ink")) {
        return k;
    }
    return QStringLiteral("line");
}

AnnotStyle defaultAnnotStyle(const QString& kind) {
    const QString k = normalizeAnnotStyleKind(kind);
    if (k == QLatin1String("highlight")) return {QStringLiteral("#facc15"), 0.0, 1.0};
    if (k == QLatin1String("underline")) return {QStringLiteral("#16a34a"), 0.0, 1.0};
    if (k == QLatin1String("strikeout")) return {QStringLiteral("#dc2626"), 0.0, 1.0};
    if (k == QLatin1String("note")) return {QStringLiteral("#facc15"), 0.0, 1.0};
    if (k == QLatin1String("square")) return {QStringLiteral("#2563eb"), 2.0, 1.0};
    if (k == QLatin1String("ink")) return {QStringLiteral("#dc2626"), 2.0, 1.0};
    return {QStringLiteral("#dc2626"), 2.0, 1.0};
}

} // namespace

AnnotStyle SettingsStore::annotStyle(const QString& kind) const {
    const QString k = normalizeAnnotStyleKind(kind);
    AnnotStyle out = defaultAnnotStyle(k);
    const QJsonObject all = load().value(QStringLiteral("annot_styles")).toObject();
    const QJsonObject item = all.value(k).toObject();
    if (item.isEmpty()) return out;
    const QString col = item.value(QStringLiteral("color")).toString().trimmed();
    if (!col.isEmpty()) out.color = col;
    if (item.contains(QStringLiteral("width"))) {
        const double w = item.value(QStringLiteral("width")).toDouble(out.width);
        out.width = (k == QLatin1String("square") || k == QLatin1String("line") || k == QLatin1String("ink"))
                        ? std::clamp(w, 0.5, 24.0)
                        : 0.0;
    }
    if (item.contains(QStringLiteral("opacity"))) {
        out.opacity = std::clamp(item.value(QStringLiteral("opacity")).toDouble(out.opacity), 0.05, 1.0);
    }
    return out;
}

void SettingsStore::setAnnotStyle(const QString& kind, const AnnotStyle& style) {
    const QString k = normalizeAnnotStyleKind(kind);
    const bool hasStroke = (k == QLatin1String("square") || k == QLatin1String("line") || k == QLatin1String("ink"));
    const AnnotStyle def = defaultAnnotStyle(k);
    const QString col = style.color.trimmed().isEmpty() ? def.color : style.color.trimmed().toLower();
    const double w = hasStroke ? std::clamp(style.width, 0.5, 24.0) : 0.0;
    const double op = std::clamp(style.opacity, 0.05, 1.0);
    QJsonObject root = load();
    QJsonObject all = root.value(QStringLiteral("annot_styles")).toObject();
    all.insert(k, QJsonObject{
        {QStringLiteral("color"), col},
        {QStringLiteral("width"), w},
        {QStringLiteral("opacity"), op},
    });
    root.insert(QStringLiteral("annot_styles"), all);
    save(root);
}
