#pragma once

#include <QHash>
#include <QImage>
#include <QListWidget>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class SettingsStore;
class HomeCardList;

class HomePage : public QWidget {
    Q_OBJECT
public:
    enum class PreviewStatus {
        Pending,
        Ready,
        Unavailable,
        Missing,
    };

    struct PreviewEntry {
        PreviewStatus status = PreviewStatus::Pending;
        QImage image;
    };

    explicit HomePage(SettingsStore* settings, bool smokeMode = false, QWidget* parent = nullptr);

    void refresh();
    void applyTheme(bool dark);
    void setHasOpenTabs(bool hasTabs);
    void setCurrentDocName(const QString& docName);
    void setPowerSaver(bool enabled);
    void setWindowMinimized(bool minimized);

    PreviewEntry lookupPreview(const QString& path) const;
    void invalidatePreview(const QString& path);
    void clearPreviewCache();
    bool isFavoritePath(const QString& path) const;
    void onPreviewReady(const QString& key, PreviewStatus status, const QImage& image);

signals:
    void openFileDialogRequested();
    void openPathRequested(const QString& path);
    void backToDocumentRequested();
    void openEditorRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void fitFavorites();
    void toggleFavoritesExpanded();
    void scheduleVisiblePreviews();
    void showContextMenu(HomeCardList* list, const QPoint& pos, bool isFavoritesList);
    void requestOpenPath(const QString& path);
    void revealInExplorer(const QString& path);

    static QString pathKey(const QString& path);

    SettingsStore* settings_ = nullptr;
    bool smokeMode_ = false;
    bool dark_ = false;
    bool favoritesExpanded_ = false;
    bool powerSaver_ = false;
    bool windowMinimized_ = false;
    int previewDprPct_ = 100;

    QVBoxLayout* rootLayout_ = nullptr;
    QPushButton* openBtn_ = nullptr;
    QPushButton* editorBtn_ = nullptr;
    QPushButton* backBtn_ = nullptr;
    QScrollArea* fileScroll_ = nullptr;
    HomeCardList* favList_ = nullptr;
    HomeCardList* recentList_ = nullptr;
    QPushButton* moreFavoritesBtn_ = nullptr;

    QTimer layoutTimer_;
    QTimer previewTimer_;
    QTimer previewPruneTimer_;
    QString pendingPruneDir_;
    QHash<QString, PreviewEntry> previews_;
    QSet<QString> favoriteKeys_;
};
