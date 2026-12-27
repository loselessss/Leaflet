#include "editor_pdf_ops.h"
#include "../i18n.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>
#include <QTranslator>

#include <cstdio>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <io.h>

namespace {

void writeReply(const QJsonObject& obj, bool newline = false) {
    const QByteArray out = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (!out.isEmpty()) {
        std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
    }
    if (newline) {
        std::fputc('\n', stdout);
    }
    std::fflush(stdout);
}

QByteArray readAllStdin() {
    QByteArray data;
    char buf[16384];
    for (;;) {
        const size_t n = std::fread(buf, 1, sizeof(buf), stdin);
        if (n == 0) break;
        data.append(buf, static_cast<int>(n));
    }
    return data;
}

bool readLineStdin(QByteArray& lineOut) {
    lineOut.clear();
    char buf[8192];
    bool gotAny = false;
    while (std::fgets(buf, sizeof(buf), stdin) != nullptr) {
        gotAny = true;
        const size_t len = std::strlen(buf);
        lineOut.append(buf, static_cast<int>(len));
        if (len > 0 && buf[len - 1] == '\n') {
            break;
        }
    }
    return gotAny;
}

int runDaemonLoop() {
    QByteArray line;
    while (readLineStdin(line)) {
        const QByteArray trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        QJsonParseError parseErr{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            writeReply(QJsonObject{{QStringLiteral("error"),
                trKo("잘못된 JSON 요청입니다: %1").arg(parseErr.errorString())}}, true);
            continue;
        }
        const QJsonObject req = doc.object();
        if (req.value(QStringLiteral("cmd")).toString() == QStringLiteral("quit")) {
            writeReply(QJsonObject{{QStringLiteral("ok"), true}}, true);
            return 0;
        }
        try {
            const QJsonObject reply = leaflet::editor::executeRequest(req);
            writeReply(reply, true);
        } catch (const std::exception& e) {
            const QString msg = QString::fromUtf8(e.what());
            writeReply(QJsonObject{{QStringLiteral("error"),
                msg.isEmpty() ? trKo("작업에 실패했습니다.") : msg}}, true);
        } catch (...) {
            writeReply(QJsonObject{{QStringLiteral("error"),
                trKo("알 수 없는 오류가 발생했습니다.")}}, true);
        }
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    QCoreApplication app(argc, argv);
    QTranslator workerTranslator;
    installLeafletWorkerTranslator(app, workerTranslator);

    bool daemonMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--daemon") == 0) {
            daemonMode = true;
            break;
        }
    }

    QString dllErr;
    if (!leaflet::editor::ensureMuPdfDllLoaded(&dllErr)) {
        writeReply(QJsonObject{{QStringLiteral("error"), dllErr}}, daemonMode);
        return 1;
    }

    if (daemonMode) {
        return runDaemonLoop();
    }

    const QByteArray input = readAllStdin();
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(input, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        writeReply(QJsonObject{{QStringLiteral("error"), trKo("잘못된 JSON 요청입니다: %1").arg(parseErr.errorString())}});
        return 1;
    }

    try {
        const QJsonObject reply = leaflet::editor::executeRequest(doc.object());
        writeReply(reply);
        return reply.contains(QStringLiteral("error")) ? 1 : 0;
    } catch (const std::exception& e) {
        const QString msg = QString::fromUtf8(e.what());
        writeReply(QJsonObject{{QStringLiteral("error"), msg.isEmpty() ? trKo("작업에 실패했습니다.") : msg}});
        return 1;
    } catch (...) {
        writeReply(QJsonObject{{QStringLiteral("error"), trKo("알 수 없는 오류가 발생했습니다.")}});
        return 1;
    }
}
