#pragma once

#include <QString>

class QWidget;

bool showWindowsShareUiForFile(
    QWidget* parentWindow,
    const QString& filePath,
    QString* errorOut = nullptr);
