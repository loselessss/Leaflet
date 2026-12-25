#include "editor_pdf_ops.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>

#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <io.h>

namespace {

void writeReply(const QJsonObject& obj) {
    const QByteArray out = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (!out.isEmpty()) {
        std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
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

} // namespace

int main(int argc, char* argv[]) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    QCoreApplication app(argc, argv);

    QString dllErr;
    if (!leaflet::editor::ensureMuPdfDllLoaded(&dllErr)) {
        writeReply(QJsonObject{{QStringLiteral("error"), dllErr}});
        return 1;
    }

    const QByteArray input = readAllStdin();
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(input, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        writeReply(QJsonObject{{QStringLiteral("error"), QStringLiteral("잘못된 JSON 요청입니다: %1").arg(parseErr.errorString())}});
        return 1;
    }

    try {
        const QJsonObject reply = leaflet::editor::executeRequest(doc.object());
        writeReply(reply);
        return reply.contains(QStringLiteral("error")) ? 1 : 0;
    } catch (const std::exception& e) {
        const QString msg = QString::fromUtf8(e.what());
        writeReply(QJsonObject{{QStringLiteral("error"), msg.isEmpty() ? QStringLiteral("작업에 실패했습니다.") : msg}});
        return 1;
    } catch (...) {
        writeReply(QJsonObject{{QStringLiteral("error"), QStringLiteral("알 수 없는 오류가 발생했습니다.")}});
        return 1;
    }
}
