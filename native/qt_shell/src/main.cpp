#include <QFileInfo>
#include "native_profile.h"
#include "main_window.h"
#include "fluent_theme.h"
#include "raster_pool.h"

#include <QApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <cstdio>
#include <cstring>
#include <windows.h>
#include <shobjidl.h>

namespace {

void writeSmokeJson(const QJsonObject& obj) {
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc >= 2 && std::strcmp(argv[1], "--raster-worker") == 0) {
        return runRasterWorker(argc, argv);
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
    const QString packagedBin = QCoreApplication::applicationDirPath() + "/_internal/native";
    if (QFileInfo::exists(packagedBin + "/spdf_d2d_renderer.dll")) {
        qputenv("LEAFLET_NATIVE_BIN", packagedBin.toUtf8());
        qputenv("LEAFLET_MUPDF_DIR", (QCoreApplication::applicationDirPath()+"/_internal/pymupdf").toUtf8());
    }
    app.setApplicationName(QStringLiteral("Leaflet"));
    applyFluentFont(&app);
    QString iconPath = findAssetPath(QStringLiteral("assets/spdf.ico"));
    if (iconPath.isEmpty()) {
        iconPath = findAssetPath(QStringLiteral("assets/spdf_256.png"));
    }
    if (!iconPath.isEmpty()) {
        app.setWindowIcon(QIcon(iconPath));
    }

    bool smoke = false;
    QString workspace = QStringLiteral("reader");
    QString initialPdf;
    const QStringList args = app.arguments();
    if (args.size()==3 && args[1]=="--profile-inspector")
        return NativeProfile::inspect(app, args[2]);
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--workspace" && i+1 < args.size()) {
            workspace = args[++i];
        } else if (args[i].startsWith("--workspace=")) {
            workspace = args[i].section('=',1);
        } else if (args[i] == QStringLiteral("--smoke")) {
            smoke = true;
        } else if (initialPdf.isEmpty() && !args[i].startsWith(QStringLiteral("--"))) {
            initialPdf = args[i];
        }
    }

    if (!args.contains("--embedded"))
        SetCurrentProcessExplicitAppUserModelID(workspace=="editor" ? L"sPDF.Desktop.Editor" : L"sPDF.Desktop");
    MainWindow window(smoke);
    const bool profiling = args.contains("--native-profile");
    if (profiling && !smoke) NativeProfile::launch(&window, [&window]{return window.profileVideoUsage();});
    if (profiling && smoke) NativeProfile::running = true;
    if (smoke) {
        if (initialPdf.isEmpty()) {
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), QStringLiteral("Missing PDF path for --smoke")},
            });
            return 1;
        }
        bool finished = false;
        QObject::connect(&window, &MainWindow::smokeFrameReady, &app,
                         [&app, &finished, &window](int pages, const QString& backend,
                                           const QString& adapter, bool isDx12,
                                           bool gpuScene, const QString& fallbackReason) {
            if (finished) return;
            finished = true;
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("pages"), pages},
                {"displayColor", window.effectiveColor()},
                {QStringLiteral("profileScopes"), NativeProfile::scopeCount()},
                {QStringLiteral("backend"), backend},
                {QStringLiteral("adapter"), adapter},
                {QStringLiteral("dx12"), isDx12},
                {QStringLiteral("gpu_scene"), gpuScene},
                {QStringLiteral("fallback_reason"), fallbackReason},
            });
            QTimer::singleShot(50, &app, &QApplication::quit);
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

    window.show();
    if (workspace == "editor") {
        QTimer::singleShot(0,&window,[&window,initialPdf]{ window.launchEditor(initialPdf); });
    } else if (!initialPdf.isEmpty()) {
        window.openDocument(initialPdf);
    }
    return app.exec();
}
