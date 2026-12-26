#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QWidget;

struct PdfFormWidget {
    int pageIndex = 0;
    int xref = 0;
    QString name;
    QString label;
    QString type; // "text", "checkbox", "radio", "combobox", "listbox", "button", "signature", "unknown"
    QRectF rect;  // PDF display coordinates
    QString value;
    QString onState = QStringLiteral("Yes");
    bool checked = false;
    bool readonly = false;
    bool required = false;
    bool multiline = false;
    bool password = false;
    bool editableCombo = false;
    bool multiselect = false;
    int maxLen = 0;
    QStringList options;
    QStringList exportOptions;
};

QVector<PdfFormWidget> parseFormWidgetsJson(const QJsonArray& arr);

void showFormFieldPopup(
    QWidget* parent,
    const PdfFormWidget& widget,
    const QRect& globalRect,
    bool darkTheme,
    std::function<void(const QJsonObject& op)> onCommit);
