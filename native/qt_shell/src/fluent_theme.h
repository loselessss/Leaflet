#pragma once

#include <QString>

class QApplication;
class QWidget;

QString findAssetPath(const QString& relativePath);
void applyFluentFont(QApplication* app);
void applyFluentTheme(QApplication* app, bool dark);
void applyWindowDarkTitleBar(QWidget* window, bool dark);
