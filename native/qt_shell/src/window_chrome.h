#pragma once

#include <QByteArray>
#include <QStackedWidget>
#include <QString>
#include <QToolButton>
#include <QVector>
#include <QWidget>

class QEvent;
class QMenuBar;
class QPaintEvent;
class QMouseEvent;
class QTabBar;
class QVBoxLayout;

class DocumentTabs : public QStackedWidget {
    Q_OBJECT
public:
    explicit DocumentTabs(QTabBar* bar, QWidget* parent = nullptr);

    QTabBar* tabBar() const { return bar_; }
    void setTabsClosable(bool enabled);
    void setMovable(bool enabled);
    void setDocumentMode(bool enabled);

    int addTab(QWidget* widget, const QString& title);
    int insertTab(int index, QWidget* widget, const QString& title);
    void removeTab(int index);

    QString tabText(int index) const;
    void setTabText(int index, const QString& text);
    void setTabToolTip(int index, const QString& text);

signals:
    void tabCloseRequested(int index);
    void tabActivated(int index);

private slots:
    void moveTab(int source, int target);

private:
    QTabBar* bar_ = nullptr;
};

class CaptionButton : public QToolButton {
    Q_OBJECT
public:
    enum class Kind {
        Minimize,
        Maximize,
        Restore,
        Close,
    };

    CaptionButton(Kind kind, QWidget* captionParent, QWidget* parent = nullptr);
    void setKind(Kind kind);
    Kind kind() const { return kind_; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Kind kind_;
    QWidget* captionParent_ = nullptr;
};

class ResizeHandle : public QWidget {
    Q_OBJECT
public:
    ResizeHandle(QWidget* ownerWindow, Qt::Edges edges, Qt::CursorShape cursor, QWidget* parent = nullptr);

protected:
    void mousePressEvent(QMouseEvent* event) override;

private:
    Qt::Edges edges_;
};

class WindowChrome : public QWidget {
    Q_OBJECT
public:
    WindowChrome(QWidget* ownerWindow, QTabBar* tabBar, QWidget* parent = nullptr);

    void applyTheme(bool dark);
    void refreshCaption();
    void setMenuBar(QMenuBar* menuBar);

signals:
    void homeRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void toggleMaximized();
    void syncResizeHandles();

    QWidget* owner_ = nullptr;
    QTabBar* bar_ = nullptr;
    QVBoxLayout* layout_ = nullptr;
    QWidget* caption_ = nullptr;
    QToolButton* brand_ = nullptr;
    QWidget* dragSpace_ = nullptr;
    CaptionButton* minimize_ = nullptr;
    CaptionButton* maximize_ = nullptr;
    CaptionButton* closeBtn_ = nullptr;
    QWidget* captionDivider_ = nullptr;
    QMenuBar* menuBar_ = nullptr;
    QVector<ResizeHandle*> resizeHandles_;
    int darkState_ = -1;
};

bool handleNativeFramelessEvent(
    QWidget* window, const QByteArray& eventType, void* message, qintptr* result);
void applyWindows11RoundedCorners(QWidget* window);
void enableWindowsAeroSnapFrame(QWidget* window);
void disableWindowsAeroSnapFrame(QWidget* window);
