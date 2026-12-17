#include "main_window.h"
#include "fluent_theme.h"

#include <QApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <cstdio>

namespace {

void writeSmokeJson(const QJsonObject& obj) {
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

} // namespace

int main(int argc, char* argv[]) {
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
    QString initialPdf;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--smoke")) {
            smoke = true;
        } else if (initialPdf.isEmpty() && !args[i].startsWith(QStringLiteral("--"))) {
            initialPdf = args[i];
        }
    }

    MainWindow window(smoke);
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
                         [&app, &finished](int pages, const QString& backend,
                                           const QString& adapter, bool isDx12,
                                           bool gpuScene, const QString& fallbackReason) {
            if (finished) return;
            finished = true;
            writeSmokeJson(QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("pages"), pages},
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
    if (!initialPdf.isEmpty()) {
        window.openDocument(initialPdf);
    }
    return app.exec();
}
