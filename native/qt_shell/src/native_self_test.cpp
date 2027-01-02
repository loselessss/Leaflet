#include "main_window.h"

#include "dx12_canvas.h"
#include "fluent_theme.h"
#include "home_page.h"
#include "pdf_bridge.h"
#include "raster_pool.h"
#include "reader_tab.h"
#include "settings_store.h"
#include "updater.h"
#include "window_chrome.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMenu>
#include <QMenuBar>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QThread>
#include <QToolBar>
#include <QToolButton>
#include <QTranslator>
#include <QUuid>
#include <QWidget>
#include <atomic>
#include <cmath>
#include <windows.h>

namespace {

void pumpEventsMs(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

struct SuiteResult {
    QJsonObject checks;
    QJsonArray failures;

    void check(const QString& name, bool cond, const QString& detail = QString()) {
        checks.insert(name, cond);
        if (!cond) {
            failures.append(detail.isEmpty() ? name : (name + QStringLiteral(": ") + detail));
        }
    }

    QJsonObject toJson(const QString& suite) const {
        return QJsonObject{
            {QStringLiteral("ok"), failures.isEmpty()},
            {QStringLiteral("suite"), suite},
            {QStringLiteral("checks"), checks},
            {QStringLiteral("failures"), failures},
        };
    }
};

QByteArray makeReleaseJson(
    const QString& tag,
    const QString& assetUrl,
    const QString& sha256Hex,
    const QString& body,
    bool includeLegacyAsset = false) {
    const QString ver = tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag;
    const QString leafletName = QStringLiteral("Leaflet_Setup_%1.exe").arg(ver);
    const QString url = assetUrl.isEmpty()
                            ? QStringLiteral("https://github.com/loselessss/Leaflet/releases/download/%1/%2")
                                  .arg(tag, leafletName)
                            : assetUrl;
    QJsonArray assets;
    if (includeLegacyAsset) {
        assets.append(QJsonObject{
            {QStringLiteral("name"), QStringLiteral("sPDF_Setup_%1.exe").arg(ver)},
            {QStringLiteral("browser_download_url"),
             QStringLiteral("https://github.com/loselessss/Leaflet/releases/download/%1/sPDF_Setup_%2.exe").arg(tag, ver)},
            {QStringLiteral("size"), 100},
            {QStringLiteral("digest"), QStringLiteral("sha256:") + sha256Hex},
        });
    }
    assets.append(QJsonObject{
        {QStringLiteral("name"), leafletName},
        {QStringLiteral("browser_download_url"), url},
        {QStringLiteral("size"), 100},
        {QStringLiteral("digest"), QStringLiteral("sha256:") + sha256Hex},
    });
    const QJsonObject root{
        {QStringLiteral("tag_name"), tag},
        {QStringLiteral("name"), QStringLiteral("Leaflet %1").arg(ver)},
        {QStringLiteral("body"), body},
        {QStringLiteral("html_url"),
         QStringLiteral("https://github.com/loselessss/Leaflet/releases/tag/%1").arg(tag)},
        {QStringLiteral("assets"), assets},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool outlineContainsTitle(const QVector<PdfOutlineItem>& items, const QString& title) {
    for (const auto& item : items) {
        if (item.title == title) return true;
    }
    return false;
}

} // namespace

QJsonObject MainWindow::runSelfTest(const QString& suite, const QStringList& extraPaths) {
    SuiteResult r;

    if (suite == QLatin1String("updater")) {
        const QString bilingual = QStringLiteral(
            "## English\n\n<!-- spdf-release-notes:start:en -->\n"
            "English release notes\n<!-- spdf-release-notes:end:en -->\n\n"
            "## 한국어\n\n<!-- spdf-release-notes:start:ko -->\n"
            "한국어 릴리스 노트\n<!-- spdf-release-notes:end:ko -->");
        r.check(QStringLiteral("notes_en"),
                localizedReleaseNotes(bilingual, QStringLiteral("en")).trimmed() ==
                    QStringLiteral("English release notes"));
        r.check(QStringLiteral("notes_ko"),
                localizedReleaseNotes(bilingual, QStringLiteral("ko")).trimmed() ==
                    QStringLiteral("한국어 릴리스 노트"));
        r.check(QStringLiteral("notes_legacy"),
                localizedReleaseNotes(QStringLiteral("Legacy body"), QStringLiteral("en")) ==
                    QStringLiteral("Legacy body"));

        r.check(QStringLiteral("trust_github_release"),
                isTrustedGitHubUrl(
                    QUrl(QStringLiteral("https://github.com/loselessss/Leaflet/releases/download/v1.99.0/Leaflet_Setup_1.99.0.exe")),
                    true));
        r.check(QStringLiteral("reject_objects_cdn_direct"),
                !isTrustedGitHubUrl(
                    QUrl(QStringLiteral("https://objects.githubusercontent.com/github-production-release-asset/test.exe")),
                    true));
        r.check(QStringLiteral("reject_http"),
                !isTrustedGitHubUrl(
                    QUrl(QStringLiteral("http://github.com/loselessss/Leaflet/releases/download/v1.99.0/Leaflet_Setup_1.99.0.exe")),
                    true));
        r.check(QStringLiteral("reject_evil_host"),
                !isTrustedGitHubUrl(QUrl(QStringLiteral("https://example.com/setup.exe")), true));

        const QByteArray dummyContent("simulated-leaflet-installer");
        const QString dummyHash = QString::fromLatin1(
            QCryptographicHash::hash(dummyContent, QCryptographicHash::Sha256).toHex());

        AvailableUpdate updKo;
        QString err;
        const bool okNewKo = parseGitHubReleaseJson(
            makeReleaseJson(QStringLiteral("v1.99.0"), QString(), dummyHash, bilingual, true),
            QStringLiteral("1.44.0"),
            QStringLiteral("ko"),
            &updKo,
            &err);
        r.check(QStringLiteral("parse_newer_ko"), okNewKo, err);
        r.check(QStringLiteral("prefers_leaflet_asset"),
                updKo.hasAsset && updKo.asset.name == QStringLiteral("Leaflet_Setup_1.99.0.exe"));
        r.check(QStringLiteral("extracts_sha256"), updKo.asset.sha256 == dummyHash);
        r.check(QStringLiteral("selected_ko_notes"),
                updKo.releaseNotes.contains(QStringLiteral("한국어 릴리스 노트")));

        AvailableUpdate updEn;
        const bool okNewEn = parseGitHubReleaseJson(
            makeReleaseJson(QStringLiteral("v1.99.0"), QString(), dummyHash, bilingual, false),
            QStringLiteral("1.44.0"),
            QStringLiteral("en"),
            &updEn,
            &err);
        r.check(QStringLiteral("parse_newer_en"),
                okNewEn && updEn.releaseNotes.contains(QStringLiteral("English release notes")));

        AvailableUpdate updSame;
        const bool okSame = parseGitHubReleaseJson(
            makeReleaseJson(QStringLiteral("v1.44.0"), QString(), dummyHash, bilingual, false),
            QStringLiteral("1.44.0"),
            QStringLiteral("en"),
            &updSame,
            &err);
        r.check(QStringLiteral("same_version_not_update"), !okSame);

        AvailableUpdate updBad;
        const bool okBad = parseGitHubReleaseJson(
            makeReleaseJson(QStringLiteral("v1.99.0"), QStringLiteral("https://example.com/setup.exe"), dummyHash, bilingual, false),
            QStringLiteral("1.44.0"),
            QStringLiteral("en"),
            &updBad,
            &err);
        r.check(QStringLiteral("rejects_untrusted_asset"), !okBad && !err.isEmpty());

        QTemporaryDir td;
        const QString filePath = td.filePath(QStringLiteral("Leaflet_Setup_1.99.0.exe"));
        QFile f(filePath);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(dummyContent);
            f.close();
        }
        r.check(QStringLiteral("sha256_valid"), verifyFileSha256(filePath, dummyHash));
        if (f.open(QIODevice::Append)) {
            f.write("X");
            f.close();
        }
        r.check(QStringLiteral("sha256_tampered"), !verifyFileSha256(filePath, dummyHash));

        const QByteArray oldLang = qgetenv("SPDF_UI_LANGUAGE");
        qputenv("SPDF_UI_LANGUAGE", "en");
        r.check(QStringLiteral("env_lang_en"),
                resolveEffectiveUpdateLanguage(settings_) == QStringLiteral("en"));
        qputenv("SPDF_UI_LANGUAGE", "ko");
        r.check(QStringLiteral("env_lang_ko"),
                resolveEffectiveUpdateLanguage(settings_) == QStringLiteral("ko"));
        if (oldLang.isEmpty()) qunsetenv("SPDF_UI_LANGUAGE");
        else qputenv("SPDF_UI_LANGUAGE", oldLang);
        return r.toJson(suite);
    }

    if (suite == QLatin1String("background_updater")) {
        r.check(QStringLiteral("msix_empty_scope"), detectInstallationScope(true).isEmpty());

        const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
        const QString stageDir = QDir(localApp).filePath(QStringLiteral("sPDF/installer-cache/update-selftest"));
        QDir().mkpath(stageDir);
        const QString stagedExe = QDir(stageDir).filePath(QStringLiteral("Leaflet_Setup_1.99.0.exe"));
        const QByteArray payload("background-staged-installer");
        {
            QFile f(stagedExe);
            if (f.open(QIODevice::WriteOnly)) {
                f.write(payload);
                f.close();
            }
        }
        cleanStagedInstallerDownloads(QStringLiteral("1.44.0"));
        r.check(QStringLiteral("keeps_newer_staged"), QFileInfo::exists(stagedExe));
        cleanStagedInstallerDownloads(QStringLiteral("1.99.0"));
        r.check(QStringLiteral("cleans_installed_staged"), !QFileInfo::exists(stagedExe));

        BackgroundUpdater bg;
        QString err;
        r.check(QStringLiteral("bg_initial_idle"), !bg.isBusy() && !bg.hasReadyUpdate());
        r.check(QStringLiteral("bg_install_on_close_false_when_empty"), !bg.installOnClose(false, &err));

        // Guard checks on launchBackgroundSilentInstaller without launching any process.
        QTemporaryDir td;
        const QString fakePath = td.filePath(QStringLiteral("Leaflet_Setup_1.99.0.exe"));
        QFile f(fakePath);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(payload);
            f.close();
        }
        AvailableUpdate upd;
        upd.version = QStringLiteral("1.99.0");
        upd.hasAsset = true;
        upd.asset.name = QStringLiteral("Leaflet_Setup_1.99.0.exe");
        upd.asset.sha256 = QString(64, QLatin1Char('0'));
        r.check(QStringLiteral("silent_refuses_bad_sha"),
                !launchBackgroundSilentInstaller(fakePath, upd, QStringLiteral("en"), QStringLiteral("/CURRENTUSER"), false, &err));
        r.check(QStringLiteral("silent_refuses_msix"),
                !launchBackgroundSilentInstaller(fakePath, upd, QStringLiteral("en"), QStringLiteral("/CURRENTUSER"), true, &err));
        r.check(QStringLiteral("silent_refuses_empty_scope"),
                !launchBackgroundSilentInstaller(fakePath, upd, QStringLiteral("en"), QString(), false, &err));
        return r.toJson(suite);
    }

    if (suite == QLatin1String("settings")) {
        SettingsStore st;
        for (const int mb : {256, 512, 1024, 2048, 0}) {
            st.setDiskCacheMb(mb);
            r.check(QStringLiteral("disk_cache_%1").arg(mb), SettingsStore().diskCacheMb() == mb);
        }
        st.setDiskCacheMb(512);
        st.setDiskCacheMb(999);
        r.check(QStringLiteral("disk_cache_rejects_invalid"), SettingsStore().diskCacheMb() == 512);

        for (const int mb : {256, 512, 0}) {
            st.setRenderCacheMb(mb);
            r.check(QStringLiteral("render_cache_%1").arg(mb), SettingsStore().renderCacheMb() == mb);
        }
        st.setRenderCacheMb(256);
        st.setRenderCacheMb(777);
        r.check(QStringLiteral("render_cache_rejects_invalid"), SettingsStore().renderCacheMb() == 256);

        QHash<QString, DisplayCalibration> cals;
        cals.insert(QStringLiteral("DELL|U2723QE|001"), DisplayCalibration{true, 27.0, QStringLiteral("16:9")});
        cals.insert(QStringLiteral("LG|HUGE|002"), DisplayCalibration{true, 150.0, QStringLiteral("99:1")});
        st.setDisplayCalibrations(cals);
        const auto loadedCals = SettingsStore().displayCalibrations();
        r.check(QStringLiteral("cal_count"), loadedCals.size() == 2);
        r.check(QStringLiteral("cal_27_exact"),
                std::fabs(loadedCals.value(QStringLiteral("DELL|U2723QE|001")).diagonalInches - 27.0) < 1e-4 &&
                    loadedCals.value(QStringLiteral("DELL|U2723QE|001")).aspectRatio == QStringLiteral("16:9"));
        r.check(QStringLiteral("cal_clamp_and_norm"),
                std::fabs(loadedCals.value(QStringLiteral("LG|HUGE|002")).diagonalInches - 120.0) < 1e-4 &&
                    loadedCals.value(QStringLiteral("LG|HUGE|002")).aspectRatio == QStringLiteral("auto"));
        st.setDisplayCalibrations({});
        r.check(QStringLiteral("cal_clear"), SettingsStore().displayCalibrations().isEmpty());

        st.setShowRulers(true);
        st.setShowGrid(true);
        r.check(QStringLiteral("rulers_grid_on"),
                SettingsStore().showRulers() && SettingsStore().showGrid());
        st.setShowRulers(false);
        st.setShowGrid(false);
        r.check(QStringLiteral("rulers_grid_off"),
                !SettingsStore().showRulers() && !SettingsStore().showGrid());

        QTemporaryDir td;
        const QString tempPdf = QDir(QDir::tempPath()).filePath(QStringLiteral("leaflet_temp_ignored.pdf"));
        st.pushRecent(tempPdf);
        r.check(QStringLiteral("recent_excludes_temp"), !SettingsStore().recentFiles().contains(tempPdf));
        const QString docsBase = QDir(QDir::homePath()).filePath(QStringLiteral("LeafletSelftestDocs"));
        QString firstPath;
        for (int i = 0; i < 35; ++i) {
            const QString p = QDir(docsBase).filePath(QStringLiteral("doc_%1.pdf").arg(i));
            if (i == 0) firstPath = p;
            st.pushRecent(p);
        }
        r.check(QStringLiteral("recent_capped_30"), SettingsStore().recentFiles().size() == 30);
        st.pushRecent(firstPath);
        r.check(QStringLiteral("recent_promotes_front"),
                SettingsStore().recentFiles().first() == QDir::toNativeSeparators(QFileInfo(firstPath).absoluteFilePath()));
        st.removeRecent(firstPath);
        r.check(QStringLiteral("recent_remove"), !SettingsStore().recentFiles().contains(firstPath));

        const QString favPath = QDir(docsBase).filePath(QStringLiteral("fav.pdf"));
        r.check(QStringLiteral("fav_toggle_on"), st.toggleFavorite(favPath) && SettingsStore().isFavorite(favPath));
        r.check(QStringLiteral("fav_toggle_off"), !st.toggleFavorite(favPath) && !SettingsStore().isFavorite(favPath));

        st.setUiLanguage(QStringLiteral("ko_KR"));
        r.check(QStringLiteral("lang_ko_norm"), SettingsStore().uiLanguage() == QStringLiteral("ko"));
        st.setUiLanguage(QStringLiteral("en_US"));
        r.check(QStringLiteral("lang_en_norm"), SettingsStore().uiLanguage() == QStringLiteral("en"));

        ReadingPosition rp;
        rp.page = 3;
        rp.zoom = 1.75;
        rp.scrollX = 42.5;
        rp.scrollY = 128.0;
        rp.twoPage = true;
        rp.rotation = 90;
        rp.valid = true;
        st.saveReadingPosition(favPath, rp);
        const ReadingPosition rp2 = SettingsStore().readingPosition(favPath);
        r.check(QStringLiteral("reading_pos_roundtrip"),
                rp2.valid && rp2.page == 3 && std::fabs(rp2.zoom - 1.75) < 1e-4 &&
                    rp2.twoPage && rp2.rotation == 90);

        SessionState ss;
        ss.activeIndex = 0;
        ss.hasGeometry = true;
        ss.x = 100;
        ss.y = 80;
        ss.width = 1200;
        ss.height = 800;
        ss.cleanShutdown = true;
        ss.tabs.append(SessionTabState{favPath, rp, QStringLiteral("bookmarks")});
        st.saveSession(ss);
        const SessionState ss2 = SettingsStore().loadSession();
        r.check(QStringLiteral("session_roundtrip"),
                ss2.tabs.size() == 1 && ss2.activeIndex == 0 && ss2.hasGeometry &&
                    ss2.width == 1200 && ss2.cleanShutdown &&
                    ss2.tabs.first().sidebarMode == QStringLiteral("bookmarks"));

        ss.cleanShutdown = false;
        st.saveSession(ss);
        const SessionState ssCrash = SettingsStore().loadSession();
        r.check(QStringLiteral("session_clean_shutdown_false_roundtrip"), !ssCrash.cleanShutdown);

        r.check(QStringLiteral("session_restore_mode_default"),
                st.sessionRestoreMode() == QLatin1String("ask"));
        st.setSessionRestoreMode(QStringLiteral("auto"));
        const bool modeAutoOk = SettingsStore().sessionRestoreMode() == QLatin1String("auto");
        st.setSessionRestoreMode(QStringLiteral("off"));
        const bool modeOffOk = SettingsStore().sessionRestoreMode() == QLatin1String("off");
        st.setSessionRestoreMode(QStringLiteral("invalid_mode"));
        const bool modeFallbackOk = SettingsStore().sessionRestoreMode() == QLatin1String("ask");
        r.check(QStringLiteral("session_restore_mode_roundtrip"),
                modeAutoOk && modeOffOk && modeFallbackOk);
        return r.toJson(suite);
    }

    if (suite == QLatin1String("raster_pool")) {
        if (extraPaths.isEmpty()) {
            r.check(QStringLiteral("has_pdf_arg"), false, QStringLiteral("Missing PDF path"));
            return r.toJson(suite);
        }
        const QString pdf = extraPaths.first();
        const PdfInfo info = PdfBridge::instance().inspect(pdf);
        if (info.pageCount < 1) {
            r.check(QStringLiteral("inspect_pdf"), false, QStringLiteral("Empty PDF"));
            return r.toJson(suite);
        }
        auto doneCount = std::make_shared<std::atomic<int>>(0);
        auto validCount = std::make_shared<std::atomic<int>>(0);
        auto cancelledRan = std::make_shared<std::atomic<bool>>(false);

        for (int i = 0; i < 6; ++i) {
            const int p = i % info.pageCount;
            RasterWorkerPool::instance().enqueueRenderBgra(
                1,
                QStringLiteral("selftest-%1").arg(i),
                pdf,
                p,
                0.5f,
                256,
                false,
                []() { return false; },
                [doneCount, validCount](QImage img) {
                    if (!img.isNull() && img.width() > 0 && img.height() > 0) {
                        validCount->fetch_add(1, std::memory_order_relaxed);
                    }
                    doneCount->fetch_add(1, std::memory_order_relaxed);
                });
        }
        RasterWorkerPool::instance().enqueueRenderBgra(
            1,
            QStringLiteral("selftest-cancelled"),
            pdf,
            0,
            0.5f,
            256,
            false,
            []() { return true; },
            [cancelledRan](QImage) { cancelledRan->store(true, std::memory_order_relaxed); });

        QElapsedTimer timer;
        timer.start();
        while (doneCount->load(std::memory_order_relaxed) < 6 && timer.elapsed() < 15000) {
            pumpEventsMs(20);
        }
        r.check(QStringLiteral("all_6_completed"), doneCount->load() == 6);
        r.check(QStringLiteral("all_6_valid_images"), validCount->load() == 6);
        r.check(QStringLiteral("precancelled_skipped"), !cancelledRan->load());

        // Stress shutdown while jobs are actively queued/running.
        for (int i = 0; i < 12; ++i) {
            RasterWorkerPool::instance().enqueueRenderBgra(
                2,
                QStringLiteral("shutdown-%1").arg(i),
                pdf,
                i % info.pageCount,
                2.0f,
                1200,
                false,
                []() { return false; },
                [](QImage) {});
        }
        QElapsedTimer shutTimer;
        shutTimer.start();
        RasterWorkerPool::instance().shutdown();
        r.check(QStringLiteral("shutdown_under_load_fast"),
                shutTimer.elapsed() < 5000,
                QStringLiteral("shutdown took %1 ms").arg(shutTimer.elapsed()));
        return r.toJson(suite);
    }

    if (suite == QLatin1String("embedded_mode")) {
        r.check(QStringLiteral("embedded_flag"), embeddedMode_);
        r.check(QStringLiteral("updater_disabled"), !isUpdaterEnabled());
        r.check(QStringLiteral("editor_blocked"), isEditorBlocked());
        if (!extraPaths.isEmpty()) {
            r.check(QStringLiteral("open_doc"), openDocument(extraPaths.first()));
            pumpEventsMs(150);
        }
        r.check(QStringLiteral("update_menu_hidden"), !checkUpdateAct_ || !checkUpdateAct_->isVisible());
        r.check(QStringLiteral("recent_menu_hidden"), !recentMenu_ || !recentMenu_->menuAction()->isVisible());
        r.check(QStringLiteral("fav_menu_hidden"), !favMenu_ || !favMenu_->menuAction()->isVisible());
        r.check(QStringLiteral("editor_act_disabled"), !openEditorAct_ || !openEditorAct_->isEnabled());
        r.check(QStringLiteral("organizer_act_disabled"), !pageOrganizerAct_ || !pageOrganizerAct_->isEnabled());
        r.check(QStringLiteral("ocr_act_disabled"), !fullOcrAct_ || !fullOcrAct_->isEnabled());
        r.check(QStringLiteral("compress_act_disabled"), !compressPdfAct_ || !compressPdfAct_->isEnabled());
        r.check(QStringLiteral("img2pdf_act_disabled"), !imagesToPdfAct_ || !imagesToPdfAct_->isEnabled());

        showHome();
        pumpEventsMs(50);
        bool homeEditorHidden = true;
        if (homePage_) {
            for (QPushButton* btn : homePage_->findChildren<QPushButton*>()) {
                if (btn->text().contains(QStringLiteral("편집")) || btn->text().contains(QStringLiteral("Editor"))) {
                    if (!btn->isHidden()) homeEditorHidden = false;
                }
            }
        }
        r.check(QStringLiteral("home_editor_hidden"), homeEditorHidden);

        const QString envSmoke = qEnvironmentVariable("LEAFLET_SMOKE_SETTINGS");
        SettingsStore().setShowRulers(true);
        r.check(QStringLiteral("embedded_does_not_write_settings"),
                envSmoke.isEmpty() || !QFileInfo::exists(envSmoke));
        return r.toJson(suite);
    }

    if (suite == QLatin1String("runtime_scenarios")) {
        if (extraPaths.size() < 3) {
            r.check(QStringLiteral("has_3_pdf_args"), false, QStringLiteral("Expected pdf1 pdf2 restricted_pdf"));
            return r.toJson(suite);
        }
        const QString pdf1 = extraPaths.at(0);
        const QString pdf2 = extraPaths.at(1);
        const QString restrictedPdf = extraPaths.at(2);

        // Scenario A: Signature/stamp canvas placement
        r.check(QStringLiteral("open_pdf1"), openDocument(pdf1));
        pumpEventsMs(200);
        ReaderTab* tab = currentTab();
        if (tab && tab->canvas()) {
            Dx12Canvas* c = tab->canvas();
            c->setEditOverlayMode(Dx12Canvas::EditOverlayMode::PlaceStamp);
            QImage stampImg(64, 32, QImage::Format_ARGB32_Premultiplied);
            stampImg.fill(QColor(30, 64, 175, 220));
            c->setStampPreview(stampImg, 0.85);
            int emittedPage = -1;
            QRectF emittedRect;
            QObject::connect(c, &Dx12Canvas::stampRectSelected, this, [&](int p, const QRectF& rect) {
                emittedPage = p;
                emittedRect = rect;
            });
            const QRectF vr = c->activePageViewportRect();
            const QPointF p0(vr.left() + 40.0, vr.top() + 40.0);
            const QPointF p1(vr.left() + 140.0, vr.top() + 90.0);
            QMouseEvent press(QEvent::MouseButtonPress, p0, c->mapToGlobal(p0.toPoint()),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, p1, c->mapToGlobal(p1.toPoint()),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent rel(QEvent::MouseButtonRelease, p1, c->mapToGlobal(p1.toPoint()),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(c, &press);
            QCoreApplication::sendEvent(c, &move);
            QCoreApplication::sendEvent(c, &rel);
            pumpEventsMs(50);
            c->clearStampPreview();
            c->setEditOverlayMode(Dx12Canvas::EditOverlayMode::None);
            r.check(QStringLiteral("stamp_canvas_placed"),
                    emittedPage == 0 && emittedRect.width() > 5.0 && emittedRect.height() > 5.0,
                    QStringLiteral("page=%1 rect=%2x%3").arg(emittedPage).arg(emittedRect.width()).arg(emittedRect.height()));

            // Scenario B: Unsaved annotation active during in-place edit
            const bool addedNote = tab->applyReaderAnnotationOp(
                QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("note")},
                    {QStringLiteral("page"), 0},
                    {QStringLiteral("x"), 120.0},
                    {QStringLiteral("y"), 120.0},
                    {QStringLiteral("text"), QStringLiteral("Unsaved note test")},
                },
                QStringLiteral("Added note"));
            r.check(QStringLiteral("unsaved_annot_created"),
                    addedNote && tab->hasUnsavedAnnotations() &&
                        tab->renderPdfPath() != tab->displayPath());
            const bool inPlaceOk = tab->applyInPlaceEdit(
                QJsonArray{QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("bookmark")},
                    {QStringLiteral("page"), 0},
                    {QStringLiteral("text"), QStringLiteral("BookmarkWhileDirty")},
                }},
                QStringLiteral("Bookmark added"));
            pumpEventsMs(150);
            const auto toc = PdfBridge::instance().outline(pdf1);
            r.check(QStringLiteral("inplace_edit_writes_display_path"),
                    inPlaceOk && outlineContainsTitle(toc, QStringLiteral("BookmarkWhileDirty")));
            r.check(QStringLiteral("unsaved_annot_preserved"), tab->hasUnsavedAnnotations());
            tab->discardReaderAnnotations();
        } else {
            r.check(QStringLiteral("tab_ready"), false);
        }

        // Scenario C: Restricted PDF copy/print permissions blocked
        r.check(QStringLiteral("restricted_blocks_copy"), !PdfBridge::instance().canCopy(restrictedPdf));
        r.check(QStringLiteral("restricted_blocks_print"), !PdfBridge::instance().canPrint(restrictedPdf));

        // Scenario D: Fragmented multi-file Unicode IPC & tab close/reopen
        const QString serverName = QStringLiteral("leaflet-selftest-") +
                                   QUuid::createUuid().toString(QUuid::WithoutBraces);
        startSingleInstanceServer(serverName);
        QLocalSocket sock;
        sock.connectToServer(serverName);
        const bool connected = sock.waitForConnected(2000);
        r.check(QStringLiteral("ipc_connected"), connected);
        if (connected) {
            const QByteArray msg = QJsonDocument(QJsonObject{
                {QStringLiteral("paths"), QJsonArray{pdf1, pdf2}},
            }).toJson(QJsonDocument::Compact) + '\n';
            const int mid = msg.size() / 2;
            sock.write(msg.left(mid));
            sock.flush();
            pumpEventsMs(40);
            sock.write(msg.mid(mid));
            sock.flush();
            for (int i = 0; i < 60 && tabs_->count() < 2; ++i) {
                pumpEventsMs(50);
            }
            sock.disconnectFromServer();
        }
        r.check(QStringLiteral("ipc_fragmented_unicode_opened_2_tabs"), tabs_->count() == 2);
        if (tabs_->count() == 2) {
            onCloseTab(1);
            pumpEventsMs(50);
            r.check(QStringLiteral("tab_closed_to_1"), tabs_->count() == 1);
            if (reopenTabAct_ && reopenTabAct_->isEnabled()) {
                reopenTabAct_->trigger();
            }
            pumpEventsMs(150);
            r.check(QStringLiteral("tab_reopened_to_2"), tabs_->count() == 2);
        }

        // Scenario E: Multi-monitor DPI calibration + WM_DPICHANGED not swallowed
        QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
        if (scr) {
            const DisplayCalibration cal27{true, 27.0, QStringLiteral("16:9")};
            const DisplayCalibration cal14{true, 14.0, QStringLiteral("16:10")};
            const double dpi27 = Dx12Canvas::computeEffectivePhysicalDpi(scr, &cal27);
            const double dpi14 = Dx12Canvas::computeEffectivePhysicalDpi(scr, &cal14);
            r.check(QStringLiteral("dpi_calibration_distinct"), dpi14 > dpi27 + 20.0);
            if (auto* t0 = currentTab(); t0 && t0->canvas()) {
                QHash<QString, DisplayCalibration> map;
                map.insert(Dx12Canvas::monitorCalibrationKey(scr), cal14);
                t0->canvas()->setDisplayCalibrations(map);
                t0->canvas()->actualSize();
                const double z14 = t0->canvas()->zoom();
                map.insert(Dx12Canvas::monitorCalibrationKey(scr), cal27);
                t0->canvas()->setDisplayCalibrations(map);
                t0->canvas()->actualSize();
                const double z27 = t0->canvas()->zoom();
                r.check(QStringLiteral("actual_size_follows_calibration"), z14 > z27);
            }
        }
        MSG fakeMsg{};
        fakeMsg.hwnd = reinterpret_cast<HWND>(winId());
        fakeMsg.message = 0x02E0; // WM_DPICHANGED
        qintptr res = 0;
        const bool swallowed = nativeEvent(QByteArrayLiteral("windows_generic_MSG"), &fakeMsg, &res);
        r.check(QStringLiteral("wm_dpichanged_not_swallowed"), !swallowed);

        return r.toJson(suite);
    }

    if (suite == QLatin1String("ui_runtime")) {
        if (extraPaths.size() < 2) {
            r.check(QStringLiteral("args"), false, QStringLiteral("Expected 2 PDF paths"));
            return r.toJson(suite);
        }
        const QString pdf1 = extraPaths[0];
        const QString pdf2 = extraPaths[1];

        // 1. Compiled leaflet_en.qm runtime QTranslator check
        {
            QTranslator enTrans;
            const QString qmPath = findAssetPath(QStringLiteral("pdfeditor/catalogs/leaflet_en.qm"));
            const bool loaded = !qmPath.isEmpty() && enTrans.load(qmPath);
            r.check(QStringLiteral("en_qm_loaded"), loaded, qmPath);
            if (loaded) {
                auto hasHangul = [](const QString& s) {
                    for (const QChar ch : s) {
                        const ushort u = ch.unicode();
                        if ((u >= 0xAC00 && u <= 0xD7A3) || (u >= 0x3131 && u <= 0x318E)) return true;
                    }
                    return false;
                };
                for (const char* ko : {
                    "주석 추가",
                    "리본 메뉴",
                    "영구 먹칠 (리댁션)",
                    "프레젠테이션 모드",
                    "프레젠테이션 종료 (Esc)",
                    "하이라이트 + 메모 추가...",
                    "수정할 주석을 찾을 수 없습니다.",
                }) {
                    const QString t = enTrans.translate("LeafletKorean", ko);
                    r.check(QStringLiteral("qm_") + QString::fromUtf8(ko),
                            !t.isEmpty() && !hasHangul(t), t);
                }
            }
        }

        r.check(QStringLiteral("epub_ico_present"),
                !findAssetPath(QStringLiteral("assets/leaflet_epub.ico")).isEmpty());

        // Open PDF1 in normal window
        showNormal();
        resize(960, 700);
        enableWindowsAeroSnapFrame(this);
        show();
        pumpEventsMs(120);
        openDocument(pdf1);
        for (int i = 0; i < 60; ++i) {
            if (auto* t = currentTab(); t && t->canvas()->hasDocument()) break;
            pumpEventsMs(50);
        }
        ReaderTab* tab = currentTab();
        r.check(QStringLiteral("ui_tab_ready"), tab && tab->canvas()->hasDocument());
        if (!tab || !tab->canvas()->hasDocument()) return r.toJson(suite);

        // 2. Presentation Mode (F5) & Full Screen (F11) round-trip on normal and maximized windows
        auto hasAeroFrame = [this]() -> bool {
            const HWND hwnd = reinterpret_cast<HWND>(winId());
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            const LONG_PTR want = WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MAXIMIZEBOX | WS_MINIMIZEBOX;
            return (style & want) == want;
        };
        auto checkNoDuplicateKey = [this](Qt::Key key) -> bool {
            int count = 0;
            const QKeySequence target(key);
            for (QAction* act : actions()) {
                if (act && act->isEnabled() && act->shortcut() == target) ++count;
            }
            for (QShortcut* sc : findChildren<QShortcut*>()) {
                if (sc && sc->isEnabled() && sc->key() == target) ++count;
            }
            return count == 1;
        };
        r.check(QStringLiteral("f5_single_binding"), checkNoDuplicateKey(Qt::Key_F5));
        r.check(QStringLiteral("f11_single_binding"), checkNoDuplicateKey(Qt::Key_F11));

        auto stateDetail = [&]() -> QString {
            const LONG_PTR st = GetWindowLongPtrW(reinterpret_cast<HWND>(winId()), GWL_STYLE);
            return QStringLiteral("pres=%1 full=%2 max=%3 size=%4x%5 chrome=%6 tabs=%7 menu=%8 cmd=%9 status=%10 aero=%11 style=0x%12")
                .arg(presentationActive_).arg(isFullScreen()).arg(isMaximized())
                .arg(width()).arg(height())
                .arg(!chrome_ || chrome_->isVisible())
                .arg(!captionTabBar_ || captionTabBar_->isVisible())
                .arg(!menuBar_ || menuBar_->isVisible())
                .arg(commandBar_->isVisible()).arg(statusBar()->isVisible())
                .arg(hasAeroFrame()).arg(QString::number(static_cast<qulonglong>(st), 16));
        };

        // Normal -> Presentation -> Exit (via presentationAct_->trigger())
        if (annotRectAct_) annotRectAct_->trigger();
        pumpEventsMs(40);
        r.check(QStringLiteral("pres_info_banner_before"), tab->isInfoBannerVisible());

        const QSize prevSize = size();
        togglePresentationMode();
        pumpEventsMs(120);
        r.check(QStringLiteral("pres_normal_entered"),
                presentationActive_ && isFullScreen() && !commandBar_->isVisible() &&
                !statusBar()->isVisible() && !tab->isInfoBannerVisible(),
                stateDetail());
        if (presentationAct_) {
            presentationAct_->trigger();
        } else {
            togglePresentationMode();
        }
        pumpEventsMs(150);
        const bool normalSizeRestored =
            qAbs(width() - prevSize.width()) <= 4 && qAbs(height() - prevSize.height()) <= 4;
        r.check(QStringLiteral("pres_normal_restored"),
                !presentationActive_ && !isFullScreen() && !isMaximized() &&
                normalSizeRestored &&
                (!chrome_ || chrome_->isVisible()) &&
                (!captionTabBar_ || captionTabBar_->isVisible()) &&
                (!menuBar_ || menuBar_->isVisible()) &&
                commandBar_->isVisible() && statusBar()->isVisible() &&
                hasAeroFrame(),
                stateDetail() + QStringLiteral(" prevSize=%1x%2").arg(prevSize.width()).arg(prevSize.height()));
        r.check(QStringLiteral("pres_info_banner_restored"), tab->isInfoBannerVisible());
        if (annotRectAct_) annotRectAct_->trigger();
        pumpEventsMs(40);

        // Maximized -> Presentation -> Exit
        showMaximized();
        enableWindowsAeroSnapFrame(this);
        pumpEventsMs(150);
        togglePresentationMode();
        pumpEventsMs(120);
        r.check(QStringLiteral("pres_max_entered"), presentationActive_ && isFullScreen(), stateDetail());
        togglePresentationMode();
        pumpEventsMs(180);
        r.check(QStringLiteral("pres_max_restored"),
                !presentationActive_ && !isFullScreen() && isMaximized() &&
                (!chrome_ || chrome_->isVisible()) &&
                commandBar_->isVisible() && statusBar()->isVisible() &&
                hasAeroFrame(),
                stateDetail());

        // Fullscreen (F11) round-trip from maximized
        toggleFullScreenMode();
        pumpEventsMs(120);
        r.check(QStringLiteral("full_entered"), !presentationActive_ && isFullScreen(), stateDetail());
        toggleFullScreenMode();
        pumpEventsMs(180);
        r.check(QStringLiteral("full_restored"),
                !presentationActive_ && !isFullScreen() && isMaximized() &&
                (!chrome_ || chrome_->isVisible()) &&
                commandBar_->isVisible() && statusBar()->isVisible() &&
                hasAeroFrame(),
                stateDetail());
        showNormal();
        enableWindowsAeroSnapFrame(this);
        pumpEventsMs(120);

        // 3. Ribbon Add Annotation 2-row toggle button & View -> Ribbon menu customization
        r.check(QStringLiteral("ribbon_annot_btn_exists"),
                annotRibbonBtn_ != nullptr && annotRibbonBar_ != nullptr &&
                annotRibbonBtn_->isCheckable() && annotRibbonBtn_->isEnabled());
        annotRibbonBtn_->click();
        pumpEventsMs(50);
        r.check(QStringLiteral("ribbon_annot_row2_expanded"), annotRibbonBar_->isVisible());
        annotRibbonBtn_->click();
        pumpEventsMs(50);
        r.check(QStringLiteral("ribbon_annot_row2_collapsed"), !annotRibbonBar_->isVisible());
        QAction* annotToggle = ribbonToggleActs_.value(QStringLiteral("annotations"), nullptr);
        r.check(QStringLiteral("ribbon_annot_toggle_exists"), annotToggle != nullptr);
        if (annotToggle) {
            annotToggle->setChecked(false);
            pumpEventsMs(40);
            r.check(QStringLiteral("ribbon_annot_hidden_keeps_shortcuts"),
                    !annotRibbonBtn_->isVisible() && highlightAct_->isEnabled() && noteAct_->isEnabled());
            annotToggle->setChecked(true);
            pumpEventsMs(40);
            r.check(QStringLiteral("ribbon_annot_restored"), annotRibbonBtn_->isVisible());
        }

        // 3b. Annotation style (color, stroke width, opacity) creation, live edit, and undo
        {
            const AnnotStyle greenArrow{QStringLiteral("#22c55e"), 5.0, 0.7};
            tab->applyAnnotStyleForKind(QStringLiteral("line"), greenArrow);
            const bool addStyled = tab->applyReaderAnnotationOp(
                QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("annot_arrow")},
                    {QStringLiteral("page"), 0},
                    {QStringLiteral("x0"), 80.0},
                    {QStringLiteral("y0"), 220.0},
                    {QStringLiteral("x1"), 190.0},
                    {QStringLiteral("y1"), 250.0},
                    {QStringLiteral("color"), QJsonArray{0x22 / 255.0, 0xC5 / 255.0, 0x5E / 255.0}},
                    {QStringLiteral("width"), 5.0},
                    {QStringLiteral("opacity"), 0.7},
                },
                QStringLiteral("styled arrow"));
            pumpEventsMs(80);
            const QVector<PdfAnnot> arrows1 = PdfBridge::instance().pageAnnots(tab->renderPdfPath(), 0);
            PdfAnnot styledArrow;
            for (const PdfAnnot& a : arrows1) {
                if (a.type == QLatin1String("line")) styledArrow = a;
            }
            const bool createdStyleOk = addStyled && styledArrow.color.isValid() &&
                                        std::abs(styledArrow.color.red() - 0x22) <= 4 &&
                                        std::abs(styledArrow.color.green() - 0xC5) <= 4 &&
                                        std::abs(styledArrow.color.blue() - 0x5E) <= 4 &&
                                        std::abs(styledArrow.borderWidth - 5.0f) <= 0.1f &&
                                        std::abs(styledArrow.opacity - 0.7f) <= 0.05f;
            r.check(QStringLiteral("annot_style_created_readback"), createdStyleOk,
                    QStringLiteral("%1 w=%2 op=%3").arg(styledArrow.color.name())
                        .arg(styledArrow.borderWidth).arg(styledArrow.opacity));

            tab->canvas()->selectAnnotation(styledArrow);
            pumpEventsMs(50);
            r.check(QStringLiteral("annot_select_auto_expands_row2"), annotRibbonBar_->isVisible());
            r.check(QStringLiteral("annot_style_sliders_synced"),
                    annotWidthSlider_ != nullptr && annotOpacitySlider_ != nullptr &&
                        annotWidthSlider_->value() == 10 && annotOpacitySlider_->value() == 70,
                    QStringLiteral("w=%1 op=%2")
                        .arg(annotWidthSlider_ ? annotWidthSlider_->value() : -1)
                        .arg(annotOpacitySlider_ ? annotOpacitySlider_->value() : -1));

            annotWidthSlider_->setValue(6); // 3.0pt
            pumpEventsMs(80);
            annotOpacitySlider_->setValue(85); // 85%
            pumpEventsMs(80);
            const QVector<PdfAnnot> arrows2 = PdfBridge::instance().pageAnnots(tab->renderPdfPath(), 0);
            PdfAnnot updatedArrow;
            for (const PdfAnnot& a : arrows2) {
                if (a.nm == styledArrow.nm) updatedArrow = a;
            }
            const bool updatedStyleOk = updatedArrow.color.isValid() &&
                                        std::abs(updatedArrow.color.red() - 0x22) <= 4 &&
                                        std::abs(updatedArrow.color.green() - 0xC5) <= 4 &&
                                        std::abs(updatedArrow.color.blue() - 0x5E) <= 4 &&
                                        std::abs(updatedArrow.borderWidth - 3.0f) <= 0.1f &&
                                        std::abs(updatedArrow.opacity - 0.85f) <= 0.05f &&
                                        tab->canvas()->hasSelectedAnnotation();
            r.check(QStringLiteral("annot_style_updated_keeps_selection"), updatedStyleOk,
                    QStringLiteral("%1 w=%2 op=%3 sel=%4").arg(updatedArrow.color.name())
                        .arg(updatedArrow.borderWidth).arg(updatedArrow.opacity)
                        .arg(tab->canvas()->hasSelectedAnnotation() ? 1 : 0));

            tab->undoReaderAnnotation();
            pumpEventsMs(60);
            tab->undoReaderAnnotation();
            pumpEventsMs(60);
            const QVector<PdfAnnot> arrowsUndo = PdfBridge::instance().pageAnnots(tab->renderPdfPath(), 0);
            PdfAnnot revertedArrow;
            for (const PdfAnnot& a : arrowsUndo) {
                if (a.nm == styledArrow.nm) revertedArrow = a;
            }
            r.check(QStringLiteral("annot_style_undo_restores"),
                    revertedArrow.color.isValid() &&
                        std::abs(revertedArrow.color.green() - 0xC5) <= 4 &&
                        std::abs(revertedArrow.borderWidth - 5.0f) <= 0.1f &&
                        std::abs(revertedArrow.opacity - 0.7f) <= 0.05f);

            // Presentation mode hides row 2 too
            annotRibbonBtn_->click();
            if (!annotRibbonBar_->isVisible()) annotRibbonBtn_->click();
            pumpEventsMs(40);
            togglePresentationMode();
            pumpEventsMs(100);
            r.check(QStringLiteral("presentation_hides_annot_row2"), !annotRibbonBar_->isVisible());
            togglePresentationMode();
            pumpEventsMs(100);
            tab->canvas()->clearSelectedAnnotation();
            tab->discardReaderAnnotations();
            annotRibbonUserExpanded_ = false;
            annotRibbonAutoExpanded_ = false;
            syncAnnotRibbonBar();
        }

        // 4. In-place single-page annotation refresh + undo/redo
        tab->canvas()->setZoom(1.25);
        pumpEventsMs(60);
        const int beforePage = tab->canvas()->currentPage();
        const double beforeZoom = tab->canvas()->zoom();
        const bool opOk = tab->applyReaderAnnotationOp(
            QJsonObject{
                {QStringLiteral("action"), QStringLiteral("note")},
                {QStringLiteral("page"), 0},
                {QStringLiteral("x"), 90.0},
                {QStringLiteral("y"), 90.0},
                {QStringLiteral("text"), QStringLiteral("InPlaceNote")},
            },
            QStringLiteral("Added"));
        pumpEventsMs(120);
        const auto annotsAfterAdd = PdfBridge::instance().pageAnnots(tab->renderPdfPath(), 0);
        r.check(QStringLiteral("inplace_refresh_keeps_view"),
                opOk && tab->canvas()->hasDocument() &&
                tab->canvas()->currentPage() == beforePage &&
                std::fabs(tab->canvas()->zoom() - beforeZoom) < 0.05 &&
                !annotsAfterAdd.isEmpty());
        const bool undoOk = tab->undoReaderAnnotation();
        pumpEventsMs(100);
        const bool redoOk = tab->redoReaderAnnotation();
        pumpEventsMs(100);
        r.check(QStringLiteral("inplace_undo_redo_ok"),
                undoOk && redoOk && tab->canvas()->hasDocument() &&
                !PdfBridge::instance().pageAnnots(tab->renderPdfPath(), 0).isEmpty());

        // 5. annotAtViewportPos hit-testing: small sticky note preferred inside large arrow bbox
        tab->applyReaderAnnotationOp(
            QJsonObject{
                {QStringLiteral("action"), QStringLiteral("annot_arrow")},
                {QStringLiteral("page"), 0},
                {QStringLiteral("x0"), 50.0},
                {QStringLiteral("y0"), 50.0},
                {QStringLiteral("x1"), 250.0},
                {QStringLiteral("y1"), 250.0},
            },
            QStringLiteral("Arrow added"));
        pumpEventsMs(120);
        tab->canvas()->invalidatePageAnnotsCache();
        const QRect noteVpRect = tab->canvas()->pageRectToCanvasRect(0, QRectF(90.0, 90.0, 24.0, 24.0));
        int hitPage = -1;
        PdfAnnot hitAnnot;
        const bool hitNoteOk = tab->canvas()->annotAtViewportPos(
            QPointF(noteVpRect.center()), hitPage, hitAnnot, true);
        r.check(QStringLiteral("hittest_prefers_note_over_arrow"),
                hitNoteOk && hitAnnot.type == QLatin1String("note") && !hitAnnot.nm.isEmpty(),
                hitAnnot.type);
        {
            const QPointF clickPt(noteVpRect.center());
            QMouseEvent press(QEvent::MouseButtonPress, clickPt, tab->canvas()->mapToGlobal(clickPt.toPoint()),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent rel(QEvent::MouseButtonRelease, clickPt, tab->canvas()->mapToGlobal(clickPt.toPoint()),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(tab->canvas(), &press);
            QCoreApplication::sendEvent(tab->canvas(), &rel);
            pumpEventsMs(40);
            r.check(QStringLiteral("annot_click_selected"),
                    tab->canvas()->hasSelectedAnnotation() &&
                        tab->canvas()->selectedAnnotation().type == QLatin1String("note"));
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(tab->canvas(), &esc);
            pumpEventsMs(30);
            r.check(QStringLiteral("annot_esc_cleared"), !tab->canvas()->hasSelectedAnnotation());
        }
        const QRect emptyVpRect = tab->canvas()->pageRectToCanvasRect(0, QRectF(360.0, 500.0, 20.0, 20.0));
        int missPage = -1;
        PdfAnnot missAnnot;
        const bool missOk = !tab->canvas()->annotAtViewportPos(
            QPointF(emptyVpRect.center()), missPage, missAnnot, true);
        r.check(QStringLiteral("hittest_empty_area_misses"), missOk);
        tab->discardReaderAnnotations();

        // 6. Split-view secondary canvas signal wiring & Session Restore auto-dismiss on openDocument
        tab->setSplitMode(ReaderTab::SplitMode::Horizontal);
        pumpEventsMs(80);
        Dx12Canvas* sec = tab->secondaryCanvas();
        r.check(QStringLiteral("split_secondary_signals_wired"),
                sec != nullptr && sec->hasSplitAnnotationSignalsConnected());
        tab->setSplitMode(ReaderTab::SplitMode::None);

        SessionState fakeSession;
        SessionTabState fakeTab;
        fakeTab.path = pdf2;
        fakeSession.tabs.append(fakeTab);
        showSessionRestoreBanner(fakeSession, false);
        pumpEventsMs(40);
        r.check(QStringLiteral("restore_banner_shown"),
                sessionRestoreBanner_ && sessionRestoreBanner_->isVisible() &&
                !pendingRestoreSession_.tabs.isEmpty());
        openDocument(pdf2);
        pumpEventsMs(120);
        r.check(QStringLiteral("restore_banner_autodismissed"),
                (!sessionRestoreBanner_ || !sessionRestoreBanner_->isVisible()) &&
                pendingRestoreSession_.tabs.isEmpty());

        return r.toJson(suite);
    }

    if (suite == QLatin1String("embedded_preview")) {
        if (extraPaths.size() < 6) {
            r.check(QStringLiteral("args"), false, QStringLiteral("Expected 6 document paths"));
            return r.toJson(suite);
        }
        const QString epub3 = extraPaths[0];
        const QString epub2 = extraPaths[1];
        const QString epubNoCover = extraPaths[2];
        const QString hwpx = extraPaths[3];
        const QString hwp = extraPaths[4];
        const QString hwpNoPreview = extraPaths[5];

        auto runWorkerPreview = [](const QString& path, int maxDim, bool& okOut) -> QImage {
            std::atomic<bool> done{false};
            QImage result;
            RasterWorkerPool::instance().enqueueRenderHomePreview(
                2,
                QStringLiteral("SelfTest Home preview"),
                path,
                0.525f,
                maxDim,
                []() { return false; },
                [&](QImage img) {
                    result = std::move(img);
                    done.store(true, std::memory_order_release);
                });
            QElapsedTimer timer;
            timer.start();
            while (!done.load(std::memory_order_acquire) && timer.elapsed() < 15000) {
                QThread::msleep(10);
            }
            okOut = done.load(std::memory_order_acquire);
            return result;
        };

        auto matchesDominantColor = [](const QImage& img, int tr, int tg, int tb) -> bool {
            if (img.isNull() || img.width() <= 0 || img.height() <= 0) return false;
            const QColor c = img.pixelColor(img.width() / 2, img.height() / 2);
            return std::abs(c.red() - tr) <= 20 &&
                   std::abs(c.green() - tg) <= 20 &&
                   std::abs(c.blue() - tb) <= 20;
        };

        // 1. EPUB 3 cover-image (red)
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(epub3, 360);
            r.check(QStringLiteral("epub3_direct_ok"),
                    !direct.isNull() && std::max(direct.width(), direct.height()) <= 360 &&
                        matchesDominantColor(direct, 220, 40, 40),
                    QStringLiteral("%1x%2").arg(direct.width()).arg(direct.height()));
            bool done = false;
            const QImage viaPool = runWorkerPreview(epub3, 360, done);
            r.check(QStringLiteral("epub3_worker_ok"),
                    done && !viaPool.isNull() && matchesDominantColor(viaPool, 220, 40, 40));
        }

        // 2. EPUB 2 meta cover -> XHTML wrapper (green)
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(epub2, 360);
            r.check(QStringLiteral("epub2_direct_ok"),
                    !direct.isNull() && std::max(direct.width(), direct.height()) <= 360 &&
                        matchesDominantColor(direct, 30, 170, 70),
                    QStringLiteral("%1x%2").arg(direct.width()).arg(direct.height()));
        }

        // 3. EPUB without cover -> direct returns null, worker falls back to page-0 render
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(epubNoCover, 360);
            r.check(QStringLiteral("epub_nocover_direct_null"), direct.isNull());
            bool done = false;
            const QImage viaPool = runWorkerPreview(epubNoCover, 360, done);
            r.check(QStringLiteral("epub_nocover_worker_fallback_ok"), done && !viaPool.isNull(),
                    QStringLiteral("%1x%2").arg(viaPool.width()).arg(viaPool.height()));
        }

        // 4. HWPX Preview/PrvImage.png (blue)
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(hwpx, 360);
            r.check(QStringLiteral("hwpx_direct_ok"),
                    !direct.isNull() && matchesDominantColor(direct, 35, 95, 220),
                    QStringLiteral("%1x%2").arg(direct.width()).arg(direct.height()));
            bool done = false;
            const QImage viaPool = runWorkerPreview(hwpx, 360, done);
            r.check(QStringLiteral("hwpx_worker_ok"),
                    done && !viaPool.isNull() && matchesDominantColor(viaPool, 35, 95, 220));
        }

        // 5. HWP OLE2 PrvImage (orange)
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(hwp, 360);
            r.check(QStringLiteral("hwp_direct_ok"),
                    !direct.isNull() && matchesDominantColor(direct, 235, 130, 25),
                    QStringLiteral("%1x%2").arg(direct.width()).arg(direct.height()));
            bool done = false;
            const QImage viaPool = runWorkerPreview(hwp, 360, done);
            r.check(QStringLiteral("hwp_worker_ok"),
                    done && !viaPool.isNull() && matchesDominantColor(viaPool, 235, 130, 25));
        }

        // 6. HWP without PrvImage -> clean null (icon fallback)
        {
            const QImage direct = PdfBridge::instance().extractEmbeddedPreview(hwpNoPreview, 360);
            r.check(QStringLiteral("hwp_nopreview_direct_null"), direct.isNull());
            bool done = false;
            const QImage viaPool = runWorkerPreview(hwpNoPreview, 360, done);
            r.check(QStringLiteral("hwp_nopreview_worker_null"), done && viaPool.isNull());
        }

        RasterWorkerPool::instance().shutdown();
        return r.toJson(suite);
    }

    r.check(QStringLiteral("known_suite"), false, QStringLiteral("Unknown suite: ") + suite);
    return r.toJson(suite);
}
