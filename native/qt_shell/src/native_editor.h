#pragma once

#include "dx12_canvas.h"
#include "settings_store.h"

#include <QMainWindow>
#include <QString>
#include <functional>
#include <memory>

class SceneService;

struct EditorLaunchOptions {
    QString pdfPath;
    SceneService* sceneService = nullptr;
    int sidebarWidth = 200;
    bool cpuDefault = false;
    bool darkTheme = false;
    bool docNight = false;
    ReadingPosition initialView;
    std::function<void()> onSavedInPlace;
};

class EditorWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit EditorWindow(EditorLaunchOptions options, QWidget* parent = nullptr);
    ~EditorWindow() override;

    QString sourcePath() const { return sourcePath_; }
    void applyTheme(bool dark, bool docNight);
    void setCpuMode(bool cpu);

protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    QString sourcePath_;
};
