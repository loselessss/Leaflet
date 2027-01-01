#include <QFileInfo>
#include "native_profile.h"
#include "main_window.h"
#include "fluent_theme.h"
#include "raster_pool.h"
#include "settings_store.h"

#include <QApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTimer>
#include <QTranslator>
#include <cstdio>
#include <cstring>
#include <windows.h>
#include <shobjidl.h>

bool leafletIsMeteredConnection();

namespace {

void writeSmokeJson(const QJsonObject& obj) {
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

bool isMsixPackaged() {
    using Fn = LONG (WINAPI*)(UINT32*, PWSTR);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return false;
    auto fn = reinterpret_cast<Fn>(GetProcAddress(k32, "GetCurrentPackageFullName"));
    if (!fn) return false;
    UINT32 len = 0;
    const LONG rc = fn(&len, nullptr);
    return rc == 122 /* ERROR_INSUFFICIENT_BUFFER */ || rc == 0 /* ERROR_SUCCESS */;
}

QString packagedWorkspaceHint() {
    using Fn = LONG (WINAPI*)(UINT32*, PWSTR);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return {};
    auto fn = reinterpret_cast<Fn>(GetProcAddress(k32, "GetCurrentApplicationUserModelId"));
    if (!fn) return {};
    UINT32 len = 0;
    if (fn(&len, nullptr) != 122 || len == 0 || len > 512) return {};
    std::wstring buf(len, L'\0');
    if (fn(&len, buf.data()) != 0) return {};
    const QString aumid = QString::fromWCharArray(buf.c_str());
    if (aumid.endsWith(QStringLiteral("!Editor"), Qt::CaseInsensitive)) {
        return QStringLiteral("editor");
    }
    return QStringLiteral("reader");
}

QString singleInstanceName() {
    const QString user = qEnvironmentVariable("USERNAME");
    return QStringLiteral("Leaflet-SingleInstance-%1").arg(user.isEmpty() ? QStringLiteral("default") : user);
}

bool tryForwardToExistingInstance(const QStringList& pdfPaths) {
    QLocalSocket socket;
    socket.connectToServer(singleInstanceName());
    if (!socket.waitForConnected(200)) {
        return false;
    }
    QJsonObject msg;
    msg.insert(QStringLiteral("action"), QStringLiteral("open"));
    QJsonArray paths;
    for (const QString& pdfPath : pdfPaths) {
        if (!pdfPath.isEmpty()) {
            paths.append(QFileInfo(pdfPath).absoluteFilePath());
        }
    }
    msg.insert(QStringLiteral("paths"), paths);
    socket.write(QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    socket.waitForBytesWritten(300);
    socket.disconnectFromServer();
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc >= 2 && std::strcmp(argv[1], "--raster-worker") == 0) {
        return runRasterWorker(argc, argv);
    }

    // Parse workspace / mode flags before creating QApplication so AppUserModelID
    // is locked in before Windows Shell sees any window handle.
    bool smoke = false;
    bool smokePanZoom = false;
    bool smokeParity = false;
    QString selfTestSuite;
    QString scanPdf;
    bool embedded = false;
    bool readOnly = false;
    bool newWindow = false;
    bool hasExplicitWorkspace = false;
    bool hasPositionalFile = false;
    QString workspace = QStringLiteral("reader");
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--workspace") && i + 1 < argc) {
            workspace = QString::fromLocal8Bit(argv[++i]);
            hasExplicitWorkspace = true;
        } else if (arg.startsWith(QStringLiteral("--workspace="))) {
            workspace = arg.section(QLatin1Char('='), 1);
            hasExplicitWorkspace = true;
        } else if (arg == QStringLiteral("--scan-pdf") && i + 1 < argc) {
            ++i;
        } else if (arg.startsWith(QStringLiteral("--scan-pdf="))) {
            continue;
        } else if (arg == QStringLiteral("--smoke")) {
            smoke = true;
        } else if (arg == QStringLiteral("--smoke-pan-zoom")) {
            smoke = true;
            smokePanZoom = true;
        } else if (arg == QStringLiteral("--smoke-parity")) {
            smoke = true;
            smokeParity = true;
        } else if (arg == QStringLiteral("--self-test") && i + 1 < argc) {
            smoke = true;
            selfTestSuite = QString::fromLocal8Bit(argv[++i]);
        } else if (arg.startsWith(QStringLiteral("--self-test="))) {
            smoke = true;
            selfTestSuite = arg.section(QLatin1Char('='), 1);
        } else if (arg == QStringLiteral("--embedded")) {
            embedded = true;
        } else if (arg == QStringLiteral("--read-only")) {
            readOnly = true;
        } else if (arg == QStringLiteral("--new-window")) {
            newWindow = true;
        } else if (!arg.startsWith(QStringLiteral("--"))) {
            hasPositionalFile = true;
        }
    }

    const bool packaged = isMsixPackaged();
    if (!hasExplicitWorkspace && packaged) {
        const QString hint = packagedWorkspaceHint();
        if (!hint.isEmpty()) workspace = hint;
    } else if (!smoke && !embedded && !newWindow && !hasExplicitWorkspace && !hasPositionalFile) {
        workspace = SettingsStore().startupWorkspace();
    }
    if (!embedded && !packaged) {
        SetCurrentProcessExplicitAppUserModelID(
            workspace == QStringLiteral("editor") ? L"sPDF.Desktop.Editor" : L"sPDF.Desktop");
    }

    if (qEnvironmentVariable("LEAFLET_DX12_TILES") != QStringLiteral("0")) {
        if (!qEnvironmentVariableIsSet("LEAFLET_DX12_COLOR_IMPORT")) {
            qputenv("LEAFLET_DX12_COLOR_IMPORT", "1");
        }
        if (!qEnvironmentVariableIsSet("LEAFLET_DX12_CMYK")) {
            qputenv("LEAFLET_DX12_CMYK", "1");
        }
        if (!qEnvironmentVariableIsSet("LEAFLET_CMYK_PAGE")) {
            qputenv("LEAFLET_CMYK_PAGE", "1");
        }
    }
    QApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, []() {
        RasterWorkerPool::instance().shutdown();
    });
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString packagedBin = appDir + QStringLiteral("/_internal/native");
    if (QFileInfo::exists(packagedBin + QStringLiteral("/spdf_d2d_renderer.dll"))) {
        qputenv("LEAFLET_NATIVE_BIN", packagedBin.toUtf8());
        if (QFileInfo::exists(appDir + QStringLiteral("/mupdfcpp64.dll"))) {
            qputenv("LEAFLET_MUPDF_DIR", appDir.toUtf8());
        } else if (QFileInfo::exists(appDir + QStringLiteral("/_internal/pymupdf/mupdfcpp64.dll"))) {
            qputenv("LEAFLET_MUPDF_DIR", (appDir + QStringLiteral("/_internal/pymupdf")).toUtf8());
        }
    }
    app.setApplicationName(QStringLiteral("Leaflet"));
    applyFluentFont(&app);
    QTranslator appTranslator;
    QString uiLang = qEnvironmentVariable("SPDF_UI_LANGUAGE").trimmed().toLower().section(QLatin1Char('-'), 0, 0);
    if (uiLang.isEmpty()) {
        uiLang = SettingsStore().uiLanguage();
    }
    uiLang = (uiLang == QStringLiteral("ko")) ? QStringLiteral("ko") : QStringLiteral("en");
    qputenv("SPDF_UI_LANGUAGE", uiLang.toUtf8());
    const QString qmRel = (uiLang == QStringLiteral("ko"))
                              ? QStringLiteral("pdfeditor/catalogs/leaflet_ko.qm")
                              : QStringLiteral("pdfeditor/catalogs/leaflet_en.qm");
    const QString qm = findAssetPath(qmRel);
    if (!qm.isEmpty() && appTranslator.load(qm)) {
        app.installTranslator(&appTranslator);
    }
    QString iconPath = findAssetPath(QStringLiteral("assets/spdf.ico"));
    if (iconPath.isEmpty()) {
        iconPath = findAssetPath(QStringLiteral("assets/spdf_256.png"));
    }
    if (!iconPath.isEmpty()) {
        app.setWindowIcon(QIcon(iconPath));
    }

    QStringList initialPdfs;
    const QStringList args = app.arguments();
    if (args.size() == 3 && args[1] == QStringLiteral("--profile-inspector")) {
        return NativeProfile::inspect(app, args[2]);
    }
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--workspace") && i + 1 < args.size()) {
            ++i;
        } else if (args[i] == QStringLiteral("--scan-pdf") && i + 1 < args.size()) {
            scanPdf = args[++i];
        } else if (args[i].startsWith(QStringLiteral("--scan-pdf="))) {
            scanPdf = args[i].section(QLatin1Char('='), 1);
        } else if (args[i] == QStringLiteral("--self-test") && i + 1 < args.size()) {
            ++i;
        } else if (args[i].startsWith(QStringLiteral("--"))) {
            continue;
        } else {
            initialPdfs.append(args[i]);
        }
    }
    const QString initialPdf = initialPdfs.isEmpty() ? QString() : initialPdfs.first();

    // Reuse existing instance when launched again from Explorer or Start menu.
    if (!smoke && !embedded && !newWindow && workspace != QStringLiteral("editor")) {
        if (tryForwardToExistingInstance(initialPdfs)) {
            return 0;
        }
    }

    // Respect startup_workspace preference when launched with no explicit file or flag.
    if (!smoke && !embedded && !newWindow && !hasExplicitWorkspace && initialPdfs.isEmpty()) {
        workspace = SettingsStore().startupWorkspace();
    }

    MainWindow window(smoke);
    const bool profiling = args.contains(QStringLiteral("--native-profile"));
    if (profiling && !smoke) {
        NativeProfile::launch(&window, [&window] { return window.profileVideoUsage(); });
    }
    if (profiling && smoke) {
        NativeProfile::running = true;
    }
    if (smoke) {
        if (!selfTestSuite.isEmpty()) {
            window.setAttribute(Qt::WA_ShowWithoutActivating, true);
            if (selfTestSuite == QLatin1String("ui_runtime")) {
                window.setWindowFlags(window.windowFlags() | Qt::WindowDoesNotAcceptFocus);
                window.setWindowOpacity(0.0);
                window.resize(960, 700);
                window.move(80, 80);
            } else {
                window.setWindowFlags(window.windowFlags() | Qt::Tool | Qt::WindowDoesNotAcceptFocus);
                window.setWindowOpacity(0.0);
                window.move(-32000, -32000);
            }
            window.show();
            QApplication::processEvents();
            QJsonObject result = window.runSelfTest(selfTestSuite, initialPdfs);
            writeSmokeJson(result);
            return result.value(QStringLiteral("ok")).toBool(false) ? 0 : 1;
        }
        if (initialPdf.isEmpty()) {
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Missing PDF path for --smoke")},
            });
            return 1;
        }
        if (smokeParity) {
            window.setAttribute(Qt::WA_ShowWithoutActivating, true);
            window.setWindowFlags(window.windowFlags() | Qt::Tool | Qt::WindowDoesNotAcceptFocus);
            window.setWindowOpacity(0.0);
            window.move(-32000, -32000);
            window.show();
            QApplication::processEvents();
            QJsonObject result = window.runParitySmoke(initialPdf, scanPdf, uiLang);
            writeSmokeJson(result);
            return result.value(QStringLiteral("ok")).toBool(false) ? 0 : 1;
        }
        bool finished = false;
        QObject::connect(&window, &MainWindow::smokeFrameReady, &app,
                         [&app, &finished, &window, smokePanZoom, embedded, readOnly, uiLang](int pages, const QString& backend,
                                           const QString& adapter, bool isDx12,
                                           bool gpuScene, const QString& fallbackReason) {
            if (finished) return;
            finished = true;
            if (!smokePanZoom) {
                writeSmokeJson(QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("pages"), pages},
                    {QStringLiteral("displayColor"), window.effectiveColor()},
                    {QStringLiteral("profileScopes"), NativeProfile::scopeCount()},
                    {QStringLiteral("backend"), backend},
                    {QStringLiteral("adapter"), adapter},
                    {QStringLiteral("dx12"), isDx12},
                    {QStringLiteral("gpu_scene"), gpuScene},
                    {QStringLiteral("fallback_reason"), fallbackReason},
                    {QStringLiteral("powerSaver"), window.isPowerSaver()},
                    {QStringLiteral("meteredConnection"), leafletIsMeteredConnection()},
                    {QStringLiteral("embedded"), embedded},
                    {QStringLiteral("readOnly"), readOnly},
                    {QStringLiteral("updaterEnabled"), window.isUpdaterEnabled()},
                    {QStringLiteral("editorBlocked"), window.isEditorBlocked()},
                    {QStringLiteral("uiLanguage"), uiLang},
                    {QStringLiteral("trFileMenu"), QCoreApplication::translate("LeafletKorean", "파일(&F)")},
                    {QStringLiteral("qtSaveButton"), QCoreApplication::translate("QPlatformTheme", "Save")},
                });
                QTimer::singleShot(50, &app, &QApplication::quit);
                return;
            }
            QTimer::singleShot(150, &app, [&app, &window, pages, backend, adapter, isDx12, gpuScene, fallbackReason]() {
                Dx12Canvas* canvas = window.activeCanvas();
                if (!canvas) {
                    writeSmokeJson(QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), QStringLiteral("No active canvas for --smoke-pan-zoom")},
                    });
                    app.exit(1);
                    return;
                }
                const qint32 sharpHr = canvas->lastSharpRequestHr();
                canvas->setZoom(2.5);
                canvas->repaint();
                QApplication::processEvents();
                QTimer::singleShot(150, &app, [&app, &window, pages, backend, adapter, isDx12, gpuScene, fallbackReason, sharpHr]() {
                    Dx12Canvas* canvas = window.activeCanvas();
                    if (!canvas) { app.exit(1); return; }
                    canvas->setScrollX(120.0);
                    canvas->setScrollY(120.0);
                    canvas->repaint();
                    QApplication::processEvents();
                    QTimer::singleShot(150, &app, [&app, &window, pages, backend, adapter, isDx12, gpuScene, fallbackReason, sharpHr]() {
                        Dx12Canvas* canvas = window.activeCanvas();
                        if (!canvas) { app.exit(1); return; }
                        canvas->fitPage();
                        canvas->repaint();
                        QApplication::processEvents();
                        QTimer::singleShot(150, &app, [&app, &window, pages, backend, adapter, isDx12, gpuScene, fallbackReason, sharpHr]() {
                            Dx12Canvas* canvas = window.activeCanvas();
                            writeSmokeJson(QJsonObject{
                                {QStringLiteral("ok"), true},
                                {QStringLiteral("pages"), pages},
                                {QStringLiteral("displayColor"), window.effectiveColor()},
                                {QStringLiteral("backend"), backend},
                                {QStringLiteral("adapter"), adapter},
                                {QStringLiteral("dx12"), isDx12},
                                {QStringLiteral("gpu_scene"), gpuScene},
                                {QStringLiteral("fallback_reason"), fallbackReason},
                                {QStringLiteral("sharp_request_hr"), static_cast<qint64>(sharpHr)},
                                {QStringLiteral("zoom_after_fit"), canvas ? canvas->zoom() : 0.0},
                                {QStringLiteral("powerSaver"), window.isPowerSaver()},
                                {QStringLiteral("meteredConnection"), leafletIsMeteredConnection()},
                            });
                            QTimer::singleShot(50, &app, &QApplication::quit);
                        });
                    });
                });
            });
        });

        QTimer::singleShot(15000, &app, [&app, &finished]() {
            if (finished) return;
            finished = true;
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Timed out waiting for first rendered frame")},
            });
            app.exit(1);
        });

        window.setAttribute(Qt::WA_ShowWithoutActivating, true);
        window.setWindowFlags(window.windowFlags() | Qt::Tool | Qt::WindowDoesNotAcceptFocus);
        window.setWindowOpacity(0.0);
        window.move(-32000, -32000);
        window.show();
        if (!window.openDocument(initialPdf)) {
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Failed to open PDF")},
            });
            return 1;
        }
        return app.exec();
    }

    if (!embedded && !newWindow) {
        window.startSingleInstanceServer(singleInstanceName());
    }
    window.restoreStartupSession(initialPdfs, !embedded && !newWindow && workspace != QStringLiteral("editor"));
    window.show();
    if (!embedded && !packaged) {
        window.scheduleAutoUpdateCheck();
    }
    if (workspace == QStringLiteral("editor")) {
        QTimer::singleShot(0, &window, [&window, initialPdf] { window.launchEditor(initialPdf); });
    }
    return app.exec();
}
