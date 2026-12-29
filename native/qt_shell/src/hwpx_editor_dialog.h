#pragma once

#include <QString>
#include <functional>

class QWidget;

struct HwpxEditorPanelCallbacks {
    std::function<void(const QString& snippet)> onLocateText;
    std::function<void()> onSaved;
    std::function<void()> onCloseRequested;
};

// Creates a dockable HWPX editor panel (body/table runs + memos) with live locate & save hooks.
// Returns nullptr if inspecting the HWPX fails (warning is shown).
QWidget* createHwpxEditorPanel(
    const QString& hwpxPath,
    bool darkTheme,
    HwpxEditorPanelCallbacks callbacks,
    QWidget* parent = nullptr);

bool showHwpxEditorDialog(QWidget* parent, const QString& hwpxPath, bool darkTheme);
