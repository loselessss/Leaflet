#pragma once

#include <QImage>

class QWidget;

struct SignatureResult {
    QImage image;      // RGBA8888 with transparent background
    double opacity = 1.0;
};

QImage removeStampWhiteBackground(const QImage& src, int threshold = 232, bool trimTransparent = true);

bool showSignatureDialog(QWidget* parent, bool darkTheme, SignatureResult* out);
