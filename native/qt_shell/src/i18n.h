#pragma once

#include <QCoreApplication>
#include <QString>

inline QString trKo(const char* text) {
    return QCoreApplication::translate("LeafletKorean", text);
}

inline QString trKo(const QString& text) {
    return QCoreApplication::translate("LeafletKorean", text.toUtf8().constData());
}
