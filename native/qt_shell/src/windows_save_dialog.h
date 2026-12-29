#pragma once

#include <QString>

class QWidget;

struct SavePdfOptions {
    bool removeMetadata = false;
    bool removeEditingData = false;
    bool illustratorCompatible = false;
    bool savePdfA = false;
    bool rasterize = false;
    int rasterizeDpi = 200;

    bool hasAnyOption() const {
        return removeMetadata || removeEditingData || illustratorCompatible || savePdfA || rasterize;
    }

    int activeCount() const {
        return (removeMetadata ? 1 : 0) +
               (removeEditingData ? 1 : 0) +
               (illustratorCompatible ? 1 : 0) +
               (savePdfA ? 1 : 0) +
               (rasterize ? 1 : 0);
    }
};

struct SaveAsDialogResult {
    bool accepted = false;
    QString filePath;
    SavePdfOptions options;
};

SaveAsDialogResult showWindowsSavePdfDialog(
    QWidget* parent,
    const QString& title,
    const QString& initialPath,
    bool allowOptions = true);
