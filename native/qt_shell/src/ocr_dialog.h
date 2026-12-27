#pragma once

#include <QJsonArray>
#include <QString>
#include <functional>

class QWidget;

bool showFullOcrDialog(
    QWidget* parent,
    const QString& pdfPath,
    int pageCount,
    int currentPage,
    const std::function<void(const QJsonArray& ocrOps)>& onApplyOcrOps = nullptr,
    const QString& displayFileName = QString());
