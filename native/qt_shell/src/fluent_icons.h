#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

// Render resolution-independent pure vector Fluent icons on a cohesive 24x24 grid.
// Supports native Qt 6 HiDPI scaling via direct QPainter rendering and scaledPixmap().
QIcon fluentIcon(const QString& name, const QColor& overrideColor = QColor(), int size = 20);
