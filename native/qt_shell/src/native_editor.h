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
    bool embeddedInHost = false;
    ReadingPosition initialView;
    std::function<void()> onSavedInPlace;
    std::function<void()> onCloseRequested;
    std::function<void(const QString& title)> onTitleChanged;
};

class EditorWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit EditorWindow(EditorLaunchOptions options, QWidget* parent = nullptr);
    ~EditorWindow() override;

    QString sourcePath() const { return sourcePath_; }
    bool isDirty() const;
    void applyTheme(bool dark, bool docNight);
    void setCpuMode(bool cpu);
    void setDisplayCalibrations(const QHash<QString, DisplayCalibration>& map);
    void setRulersVisible(bool visible);
    void setGridVisible(bool visible);
    bool requestClose(bool deferCleanup = false);
    void finalizeClose();

protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    QString sourcePath_;
};
