#include "fluent_theme.h"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QPalette>
#include <QString>
#include <QWidget>
#include <dwmapi.h>
#include <windows.h>

QString findAssetPath(const QString& relativePath) {
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 6; ++i) {
        const QString direct = dir.filePath(relativePath);
        if (QFileInfo::exists(direct)) return direct;
        const QString bundled = dir.filePath(QStringLiteral("_internal/") + relativePath);
        if (QFileInfo::exists(bundled)) return bundled;
        if (!dir.cdUp()) break;
    }
    return {};
}

namespace {

const char kLightStylesheet[] = R"(
QWidget {
    color: #1f1f1f;
    selection-background-color: #0f6cbd;
    selection-color: #ffffff;
}

QMainWindow, QDialog, QWidget#startPage {
    background: #f3f3f3;
}

QScrollArea#startFilesScroll, QWidget#startFilesContent {
    background: transparent;
    border: 0;
}

QLabel#heroTitle {
    color: #1a1a1a;
}

QLabel#subtitle, QLabel[role="secondary"] {
    color: #616161;
}

QFrame#startCard {
    background: #ffffff;
    border: 1px solid #ebebeb;
    border-radius: 12px;
}

QFrame#startCard QLabel[role="cardTitle"] {
    color: #242424;
    font-size: 15px;
    font-weight: 600;
}

QPushButton, QToolButton {
    min-height: 28px;
    padding: 0 10px;
    background: #fbfbfb;
    border: 1px solid #d1d1d1;
    border-radius: 6px;
    color: #1f1f1f;
}

QPushButton:hover, QToolButton:hover {
    background: #f6f6f6;
    border-color: #c7c7c7;
}

QPushButton:pressed, QToolButton:pressed {
    background: #eeeeee;
    color: #525252;
}

QPushButton:focus, QToolButton:focus {
    border-color: #0f6cbd;
}

QPushButton:disabled, QToolButton:disabled {
    background: #f5f5f5;
    border-color: #e5e5e5;
    color: #a0a0a0;
}

QPushButton[accent="true"] {
    background: #0f6cbd;
    border-color: #0f6cbd;
    color: #ffffff;
    font-weight: 600;
}

QPushButton[accent="true"]:hover {
    background: #115ea3;
    border-color: #115ea3;
}

QPushButton[accent="true"]:pressed {
    background: #0c3b5e;
}

QPushButton[accent="true"]:disabled {
    background: #e5e5e5;
    border-color: #d6d6d6;
    color: #9a9a9a;
}

QLineEdit, QSpinBox {
    min-height: 28px;
    padding: 0 8px;
    background: #ffffff;
    border: 1px solid #d1d1d1;
    border-radius: 5px;
}

QLineEdit:hover, QSpinBox:hover {
    border-color: #b5b5b5;
}

QLineEdit:focus, QSpinBox:focus {
    border-color: #0f6cbd;
}

QLineEdit:disabled, QSpinBox:disabled, QComboBox:disabled {
    background: #f5f5f5;
    border-color: #e5e5e5;
    color: #a0a0a0;
}

QLineEdit QToolButton {
    min-width: 0;
    max-width: 16777215px;
    min-height: 0;
    max-height: 16777215px;
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QMenuBar {
    background: #ffffff;
    border: 0;
    border-bottom: 1px solid #e3e7ed;
    padding: 1px 8px;
    spacing: 2px;
}

QMenuBar::item {
    background: transparent;
    padding: 3px 9px;
    border-radius: 5px;
}

QMenuBar::item:selected, QMenuBar::item:pressed {
    background: rgba(0, 0, 0, 0.06);
}

QMenu {
    background: #ffffff;
    border: 1px solid #d9d9d9;
    padding: 5px;
}

QMenu::item {
    padding: 6px 28px 6px 9px;
    border-radius: 5px;
}

QMenu::item:selected {
    background: #e8f1fa;
    color: #1f1f1f;
}

QMenu::separator {
    height: 1px;
    background: #e5e5e5;
    margin: 5px 7px;
}

QToolBar#command_bar {
    background: #ffffff;
    border: 0;
    border-bottom: 1px solid #e3e7ed;
    spacing: 2px;
    padding: 2px 10px;
}

QToolBar#command_bar QToolButton {
    min-width: 30px;
    max-width: 30px;
    min-height: 28px;
    max-height: 28px;
    border: 1px solid transparent;
    background: transparent;
    border-radius: 6px;
    padding: 0;
    margin: 0 1px;
}

QToolBar#command_bar QSpinBox {
    min-height: 22px;
    max-height: 24px;
    padding: 0 4px;
}

QToolBar#command_bar QToolButton#sidebarRibbonButton {
    min-width: 22px;
    max-width: 22px;
    padding: 0 14px 0 4px;
}

QToolBar#command_bar QToolButton#annotRibbonButton {
    min-width: 34px;
    max-width: 34px;
    padding: 0 3px;
}

QToolBar#command_bar QToolButton#annotRibbonButton:checked {
    background: #e5f1fb;
    border-color: #99c6ec;
}

QToolBar#annot_ribbon_bar {
    background: #fafafa;
    border: none;
    border-bottom: 1px solid #e5e5e5;
    spacing: 2px;
    padding: 2px 8px;
}

QToolBar#annot_ribbon_bar QToolButton {
    background: transparent;
    border: 1px solid transparent;
    border-radius: 4px;
    min-height: 26px;
    max-height: 26px;
    padding: 0 5px;
    font-size: 12px;
}

QToolBar#annot_ribbon_bar QToolButton:hover {
    background: #eaeaea;
}

QToolBar#annot_ribbon_bar QToolButton:checked {
    background: #e5f1fb;
    border-color: #0f6cbd;
    color: #0b5394;
}

QToolBar#annot_ribbon_bar QToolButton:disabled {
    color: #a0a0a0;
}

QLabel#annotStyleBadge {
    background: #eef2f6;
    color: #1f2937;
    border: 1px solid #d5dbe3;
    border-radius: 4px;
    padding: 1px 7px;
    font-size: 11px;
    font-weight: 600;
}

QLabel#annotSliderLabel {
    color: #5f6368;
    font-size: 11px;
}

QLabel#annotSliderLabel:disabled {
    color: #a0a0a0;
}

QLabel#annotSliderValue {
    color: #1f2937;
    font-size: 11px;
    font-weight: 600;
}

QLabel#annotSliderValue:disabled {
    color: #a0a0a0;
}

QSlider::groove:horizontal {
    height: 4px;
    background: #d5dbe3;
    border-radius: 2px;
}

QSlider::groove:horizontal:disabled {
    background: #e5e7eb;
}

QSlider::sub-page:horizontal {
    height: 4px;
    background: #0f6cbd;
    border-radius: 2px;
}

QSlider::sub-page:horizontal:disabled {
    background: #c5ccd4;
}

QSlider::handle:horizontal {
    width: 12px;
    height: 12px;
    margin: -5px 0;
    border-radius: 7px;
    background: #ffffff;
    border: 2px solid #0f6cbd;
}

QSlider::handle:horizontal:hover {
    background: #f0f7ff;
    border-color: #115ea3;
}

QSlider::handle:horizontal:pressed {
    background: #0f6cbd;
    border-color: #0b5394;
}

QSlider::handle:horizontal:disabled {
    background: #f3f4f6;
    border-color: #c5ccd4;
}

QToolBar#command_bar QToolButton#sidebarRibbonButton::menu-indicator {
    subcontrol-position: right center;
    subcontrol-origin: padding;
    right: 4px;
    width: 8px;
    height: 8px;
}

QToolBar#command_bar QToolButton#backToReaderButton {
    min-width: 0;
    max-width: 16777215px;
    padding: 0 10px;
}

QToolBar#command_bar QToolButton[chevronOnly="true"] {
    min-width: 18px;
    max-width: 18px;
    padding: 0;
    margin-left: -2px;
}

QToolBar#command_bar QToolButton[iconChevron="true"] {
    min-width: 44px;
    max-width: 44px;
    padding: 0 4px;
}

QToolBar#command_bar QToolButton[chevronOnly="true"]::menu-indicator,
QToolBar#command_bar QToolButton[iconChevron="true"]::menu-indicator {
    image: none;
    width: 0;
    height: 0;
}

QToolBar#command_bar QToolButton[editorLabeled="true"][hasMenu="true"] {
    padding: 0 20px 0 8px;
}

QToolBar#command_bar QToolButton[splitMenu="true"] {
    min-width: 0;
    max-width: 16777215px;
    padding: 0 20px 0 8px;
}

QToolBar#command_bar QToolButton[splitMenu="true"]::menu-button {
    width: 18px;
    border: 0;
    border-left: 1px solid #e2e6ec;
    border-top-right-radius: 6px;
    border-bottom-right-radius: 6px;
    background: transparent;
}

QToolBar#command_bar QToolButton[splitMenu="true"]::menu-button:hover {
    background: #e4e8ee;
}

QFrame#editorModeBanner {
    background: #eff6ff;
    border: 0;
    border-bottom: 1px solid #bfdbfe;
}

QFrame#editorModeBanner QLabel {
    color: #1e3a8a;
    font-weight: 500;
}

QFrame#editorModeBanner QToolButton {
    min-height: 22px;
    max-height: 22px;
    padding: 0 8px;
    background: #ffffff;
    border: 1px solid #bfdbfe;
    border-radius: 5px;
    color: #1e3a8a;
}

QFrame#editorModeBanner QToolButton:hover {
    background: #dbeafe;
}

QFrame#sessionRestoreBanner {
    background: #eff6ff;
    border: 0;
    border-bottom: 1px solid #bfdbfe;
}

QFrame#sessionRestoreBanner[crash="true"] {
    background: #fffbeb;
    border-bottom: 1px solid #fde68a;
}

QFrame#sessionRestoreBanner QLabel {
    color: #1e3a8a;
    font-weight: 500;
}

QFrame#sessionRestoreBanner[crash="true"] QLabel {
    color: #92400e;
}

QFrame#sessionRestoreBanner QPushButton {
    min-height: 24px;
    max-height: 24px;
    padding: 0 12px;
    border-radius: 5px;
}

QFrame#sessionRestoreBanner QToolButton#sessionRestoreCloseBtn {
    min-width: 24px;
    max-width: 24px;
    min-height: 24px;
    max-height: 24px;
    border: 0;
    background: transparent;
    border-radius: 5px;
    padding: 0;
}

QFrame#sessionRestoreBanner QToolButton#sessionRestoreCloseBtn:hover {
    background: rgba(0, 0, 0, 0.08);
}

QToolBar#command_bar QToolButton:hover {
    background: #f0f3f7;
    border-color: transparent;
}

QToolBar#command_bar QToolButton:checked {
    background: #e8efff;
    color: #244b91;
    border: 1px solid #cfddfa;
}

QToolBar#command_bar QToolButton:disabled {
    background: transparent;
    border-color: transparent;
    color: #a0a0a0;
}

QToolBar#command_bar::separator {
    background: #dedede;
    width: 1px;
    margin: 5px 5px;
}

QTabWidget::pane {
    border: 0;
    border-top: 1px solid #e5e5e5;
    background: #f3f3f3;
}

QTabBar {
    background: #f3f3f3;
}

QTabBar::tab {
    min-width: 96px;
    min-height: 30px;
    padding: 0 12px;
    margin: 2px 1px 0 1px;
    background: transparent;
    border: 0;
    border-bottom: 2px solid transparent;
    border-radius: 5px;
    color: #525252;
}

QTabBar::tab:hover:!selected {
    background: #e9e9e9;
}

QTabBar::tab:selected {
    background: rgba(255, 255, 255, 0.72);
    border-bottom-color: #0f6cbd;
    color: #1f1f1f;
    font-weight: 600;
}

QListWidget, QTreeWidget {
    background: #fbfbfb;
    border: 1px solid #e5e5e5;
    border-radius: 7px;
    outline: none;
    padding: 3px;
}

QListWidget::item, QTreeWidget::item {
    border-radius: 6px;
    padding: 5px;
}

QListWidget::item:hover, QTreeWidget::item:hover {
    background: #f0f0f0;
}

QListWidget::item:selected, QTreeWidget::item:selected {
    background: #e3f0fa;
    color: #1f1f1f;
}

QListWidget#homeFileList, QListWidget#startFileList {
    background: transparent;
    border: 0;
    padding: 0;
}

QListWidget#homeFileList::item, QListWidget#startFileList::item {
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QToolButton#homeIconBtn {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    border: 0;
    background: transparent;
    border-radius: 6px;
    padding: 0;
}

QToolButton#homeIconBtn:hover {
    background: #e9e9e9;
}

QWidget#sidebarHeader {
    background: #f7f7f7;
    border-bottom: 1px solid #e5e5e5;
    border-right: 1px solid #e5e5e5;
}

QToolButton#sidebarTitleBtn {
    border: 0;
    background: transparent;
    font-weight: 600;
    text-align: left;
    padding: 2px 6px;
    min-height: 24px;
}

QToolButton#sidebarTitleBtn:hover {
    background: #e9e9e9;
    border-radius: 5px;
}

QToolButton#sidebarCloseButton {
    min-width: 24px;
    max-width: 24px;
    min-height: 24px;
    max-height: 24px;
    border: 0;
    background: transparent;
    border-radius: 5px;
    padding: 0;
}

QToolButton#sidebarCloseButton:hover {
    background: #e9e9e9;
}

QListWidget#thumbnailRail {
    background: #f7f7f7;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #e5e5e5;
    padding: 4px 0;
}

QListWidget#thumbnailRail::item {
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QListWidget#searchResultList {
    background: #f7f7f7;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #e5e5e5;
    padding: 4px;
}

QTreeWidget#bookmarkTree {
    background: #f7f7f7;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #e5e5e5;
    padding: 5px;
}

QTreeWidget#bookmarkTree::item {
    min-height: 26px;
}

QWidget#searchBar {
    background: #fbfbfb;
    border-bottom: 1px solid #e5e5e5;
    border-right: 1px solid #e5e5e5;
}

QWidget#searchBar > QToolButton {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    border: 1px solid transparent;
    background: transparent;
    border-radius: 6px;
    padding: 0;
}

QWidget#searchBar > QToolButton:hover {
    background: #e9e9e9;
}

QStatusBar {
    background: #f7f7f7;
    border-top: 1px solid #e5e5e5;
    color: #525252;
}

QStatusBar::item {
    border: 0;
}

QStatusBar QLineEdit, QStatusBar QSpinBox {
    min-height: 22px;
    max-height: 22px;
    padding: 0 5px;
    background: #ffffff;
    border: 1px solid #d5d5d5;
    border-radius: 4px;
}

QStatusBar QLineEdit:hover, QStatusBar QSpinBox:hover {
    border-color: #b8b8b8;
}

QStatusBar QLineEdit:focus, QStatusBar QSpinBox:focus {
    border-color: #0f6cbd;
}

QWidget#statusZoomBox QToolButton {
    min-width: 22px;
    max-width: 22px;
    min-height: 22px;
    max-height: 22px;
    background: #ffffff;
    border: 1px solid #d5d5d5;
    border-radius: 4px;
    color: #242424;
    padding: 0;
    margin: 0;
}

QWidget#statusZoomBox QToolButton:hover {
    background: #edf3fb;
    border-color: #8ab4e8;
    color: #0f6cbd;
}

QWidget#statusZoomBox QToolButton:pressed {
    background: #dbe8f7;
    border-color: #0f6cbd;
}

QWidget#statusZoomBox QToolButton:disabled {
    background: #f3f3f3;
    border-color: #e0e0e0;
    color: #a0a0a0;
}

QWidget[stepperBox="true"] QSpinBox {
    padding: 0 4px;
}

QWidget[stepperBox="true"] QToolButton {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    background: #ffffff;
    border: 1px solid #d5d5d5;
    border-radius: 5px;
    color: #242424;
    padding: 0;
    margin: 0;
}

QWidget[stepperBox="true"] QToolButton:hover {
    background: #edf3fb;
    border-color: #8ab4e8;
    color: #0f6cbd;
}

QWidget[stepperBox="true"] QToolButton:pressed {
    background: #dbe8f7;
    border-color: #0f6cbd;
}

QWidget[stepperBox="true"] QToolButton:disabled {
    background: #f3f3f3;
    border-color: #e0e0e0;
    color: #a0a0a0;
}

QSplitter::handle {
    background: #e5e5e5;
}

QSplitter::handle:horizontal {
    width: 1px;
}

QScrollBar:vertical {
    background: transparent;
    width: 12px;
    margin: 2px;
}

QScrollBar::handle:vertical {
    background: #c8c8c8;
    min-height: 28px;
    border-radius: 4px;
    margin: 2px;
}

QScrollBar::handle:vertical:hover {
    background: #a8a8a8;
}

QScrollBar:horizontal {
    background: transparent;
    height: 12px;
    margin: 2px;
}

QScrollBar::handle:horizontal {
    background: #c8c8c8;
    min-width: 28px;
    border-radius: 4px;
    margin: 2px;
}

QScrollBar::handle:horizontal:hover {
    background: #a8a8a8;
}

QScrollBar::add-line, QScrollBar::sub-line,
QScrollBar::add-page, QScrollBar::sub-page {
    background: transparent;
    border: 0;
    width: 0;
    height: 0;
}

QToolTip {
    color: #ffffff;
    background: #2b2b2b;
    border: 1px solid #444444;
    padding: 5px;
}
)";

const char kDarkStylesheet[] = R"(
QWidget {
    color: #f3f3f3;
    selection-background-color: #0f6cbd;
    selection-color: #ffffff;
}

QMainWindow, QDialog, QWidget#startPage {
    background: #202020;
}

QScrollArea#startFilesScroll, QWidget#startFilesContent {
    background: transparent;
    border: 0;
}

QLabel#heroTitle {
    color: #ffffff;
}

QLabel#subtitle, QLabel[role="secondary"] {
    color: #b8b8b8;
}

QFrame#startCard {
    background: #262626;
    border: 1px solid #383838;
    border-radius: 12px;
}

QFrame#startCard QLabel[role="cardTitle"] {
    color: #f3f3f3;
    font-size: 15px;
    font-weight: 600;
}

QPushButton, QToolButton {
    min-height: 28px;
    padding: 0 10px;
    background: #2b2b2b;
    border: 1px solid #555555;
    border-radius: 6px;
    color: #f3f3f3;
}

QPushButton:hover, QToolButton:hover {
    background: #383838;
    border-color: #555555;
}

QPushButton:pressed, QToolButton:pressed {
    background: #383838;
    color: #c7c7c7;
}

QPushButton:focus, QToolButton:focus {
    border-color: #0f6cbd;
}

QPushButton:disabled, QToolButton:disabled {
    background: #292929;
    border-color: #383838;
    color: #777777;
}

QPushButton[accent="true"] {
    background: #0f6cbd;
    border-color: #0f6cbd;
    color: #ffffff;
    font-weight: 600;
}

QPushButton[accent="true"]:hover {
    background: #115ea3;
    border-color: #115ea3;
}

QPushButton[accent="true"]:pressed {
    background: #0c3b5e;
}

QPushButton[accent="true"]:disabled {
    background: #2f2f2f;
    border-color: #3f3f3f;
    color: #707070;
}

QLineEdit, QSpinBox {
    min-height: 28px;
    padding: 0 8px;
    background: #262626;
    border: 1px solid #4a4a4a;
    border-radius: 5px;
}

QLineEdit:hover, QSpinBox:hover {
    border-color: #666666;
}

QLineEdit:focus, QSpinBox:focus {
    border-color: #60b4ff;
}

QLineEdit:disabled, QSpinBox:disabled, QComboBox:disabled {
    background: #262626;
    border-color: #383838;
    color: #777777;
}

QLineEdit QToolButton {
    min-width: 0;
    max-width: 16777215px;
    min-height: 0;
    max-height: 16777215px;
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QMenuBar {
    background: #262626;
    border: 0;
    border-bottom: 1px solid #383838;
    padding: 1px 8px;
    spacing: 2px;
}

QMenuBar::item {
    background: transparent;
    padding: 3px 9px;
    border-radius: 5px;
}

QMenuBar::item:selected, QMenuBar::item:pressed {
    background: rgba(255, 255, 255, 0.08);
}

QMenu {
    background: #262626;
    border: 1px solid #444444;
    padding: 5px;
}

QMenu::item {
    padding: 6px 28px 6px 9px;
    border-radius: 5px;
}

QMenu::item:selected {
    background: #28435c;
    color: #f3f3f3;
}

QMenu::separator {
    height: 1px;
    background: #383838;
    margin: 5px 7px;
}

QToolBar#command_bar {
    background: #262626;
    border: 0;
    border-bottom: 1px solid #383838;
    spacing: 2px;
    padding: 2px 10px;
}

QToolBar#command_bar QToolButton {
    min-width: 30px;
    max-width: 30px;
    min-height: 28px;
    max-height: 28px;
    border: 1px solid transparent;
    background: transparent;
    border-radius: 6px;
    padding: 0;
    margin: 0 1px;
}

QToolBar#command_bar QSpinBox {
    min-height: 22px;
    max-height: 24px;
    padding: 0 4px;
}

QToolBar#command_bar QToolButton#sidebarRibbonButton {
    min-width: 22px;
    max-width: 22px;
    padding: 0 14px 0 4px;
}

QToolBar#command_bar QToolButton#annotRibbonButton {
    min-width: 34px;
    max-width: 34px;
    padding: 0 3px;
}

QToolBar#command_bar QToolButton#annotRibbonButton:checked {
    background: #223b54;
    border-color: #3c6e9c;
}

QToolBar#annot_ribbon_bar {
    background: #282828;
    border: none;
    border-bottom: 1px solid #3a3a3a;
    spacing: 2px;
    padding: 2px 8px;
}

QToolBar#annot_ribbon_bar QToolButton {
    background: transparent;
    border: 1px solid transparent;
    border-radius: 4px;
    min-height: 26px;
    max-height: 26px;
    padding: 0 5px;
    font-size: 12px;
    color: #f0f0f0;
}

QToolBar#annot_ribbon_bar QToolButton:hover {
    background: #383838;
}

QToolBar#annot_ribbon_bar QToolButton:checked {
    background: #1f3a52;
    border-color: #60b4ff;
    color: #cfe8ff;
}

QToolBar#annot_ribbon_bar QToolButton:disabled {
    color: #777777;
}

QLabel#annotStyleBadge {
    background: #343942;
    color: #f0f3f7;
    border: 1px solid #484f58;
    border-radius: 4px;
    padding: 1px 7px;
    font-size: 11px;
    font-weight: 600;
}

QLabel#annotSliderLabel {
    color: #b4b9c2;
    font-size: 11px;
}

QLabel#annotSliderLabel:disabled {
    color: #6b7078;
}

QLabel#annotSliderValue {
    color: #f0f3f7;
    font-size: 11px;
    font-weight: 600;
}

QLabel#annotSliderValue:disabled {
    color: #6b7078;
}

QSlider::groove:horizontal {
    height: 4px;
    background: #484f58;
    border-radius: 2px;
}

QSlider::groove:horizontal:disabled {
    background: #34383f;
}

QSlider::sub-page:horizontal {
    height: 4px;
    background: #60b4ff;
    border-radius: 2px;
}

QSlider::sub-page:horizontal:disabled {
    background: #4f5560;
}

QSlider::handle:horizontal {
    width: 12px;
    height: 12px;
    margin: -5px 0;
    border-radius: 7px;
    background: #2b2f36;
    border: 2px solid #60b4ff;
}

QSlider::handle:horizontal:hover {
    background: #354152;
    border-color: #82c6ff;
}

QSlider::handle:horizontal:pressed {
    background: #60b4ff;
    border-color: #9cd2ff;
}

QSlider::handle:horizontal:disabled {
    background: #282c32;
    border-color: #4f5560;
}

QToolBar#command_bar QToolButton#sidebarRibbonButton::menu-indicator {
    subcontrol-position: right center;
    subcontrol-origin: padding;
    right: 4px;
    width: 8px;
    height: 8px;
}

QToolBar#command_bar QToolButton:hover {
    background: #383838;
    border-color: transparent;
}

QToolBar#command_bar QToolButton#backToReaderButton {
    min-width: 0;
    max-width: 16777215px;
    padding: 0 10px;
}

QToolBar#command_bar QToolButton[chevronOnly="true"] {
    min-width: 18px;
    max-width: 18px;
    padding: 0;
    margin-left: -2px;
}

QToolBar#command_bar QToolButton[iconChevron="true"] {
    min-width: 44px;
    max-width: 44px;
    padding: 0 4px;
}

QToolBar#command_bar QToolButton[chevronOnly="true"]::menu-indicator,
QToolBar#command_bar QToolButton[iconChevron="true"]::menu-indicator {
    image: none;
    width: 0;
    height: 0;
}

QToolBar#command_bar QToolButton[editorLabeled="true"][hasMenu="true"] {
    padding: 0 20px 0 8px;
}

QToolBar#command_bar QToolButton[splitMenu="true"] {
    min-width: 0;
    max-width: 16777215px;
    padding: 0 20px 0 8px;
}

QToolBar#command_bar QToolButton[splitMenu="true"]::menu-button {
    width: 18px;
    border: 0;
    border-left: 1px solid #3e3e3e;
    border-top-right-radius: 6px;
    border-bottom-right-radius: 6px;
    background: transparent;
}

QToolBar#command_bar QToolButton[splitMenu="true"]::menu-button:hover {
    background: #424242;
}

QFrame#editorModeBanner {
    background: #1b2a3a;
    border: 0;
    border-bottom: 1px solid #2f4763;
}

QFrame#editorModeBanner QLabel {
    color: #dbeafe;
    font-weight: 500;
}

QFrame#editorModeBanner QToolButton {
    min-height: 22px;
    max-height: 22px;
    padding: 0 8px;
    background: #23384d;
    border: 1px solid #3c5d80;
    border-radius: 5px;
    color: #dbeafe;
}

QFrame#editorModeBanner QToolButton:hover {
    background: #2c4661;
}

QFrame#sessionRestoreBanner {
    background: #1b2a3a;
    border: 0;
    border-bottom: 1px solid #2f4763;
}

QFrame#sessionRestoreBanner[crash="true"] {
    background: #332712;
    border-bottom: 1px solid #6b4e16;
}

QFrame#sessionRestoreBanner QLabel {
    color: #dbeafe;
    font-weight: 500;
}

QFrame#sessionRestoreBanner[crash="true"] QLabel {
    color: #fde68a;
}

QFrame#sessionRestoreBanner QPushButton {
    min-height: 24px;
    max-height: 24px;
    padding: 0 12px;
    border-radius: 5px;
}

QFrame#sessionRestoreBanner QToolButton#sessionRestoreCloseBtn {
    min-width: 24px;
    max-width: 24px;
    min-height: 24px;
    max-height: 24px;
    border: 0;
    background: transparent;
    border-radius: 5px;
    padding: 0;
}

QFrame#sessionRestoreBanner QToolButton#sessionRestoreCloseBtn:hover {
    background: rgba(255, 255, 255, 0.10);
}

QToolBar#command_bar QToolButton:checked {
    background: #28435c;
    color: #b4d9ff;
    border: 1px solid #416383;
}

QToolBar#command_bar QToolButton:disabled {
    background: transparent;
    border-color: transparent;
    color: #777777;
}

QToolBar#command_bar::separator {
    background: #444444;
    width: 1px;
    margin: 5px 5px;
}

QTabWidget::pane {
    border: 0;
    border-top: 1px solid #383838;
    background: #202020;
}

QTabBar {
    background: #202020;
}

QTabBar::tab {
    min-width: 96px;
    min-height: 30px;
    padding: 0 12px;
    margin: 2px 1px 0 1px;
    background: transparent;
    border: 0;
    border-bottom: 2px solid transparent;
    border-radius: 5px;
    color: #c7c7c7;
}

QTabBar::tab:hover:!selected {
    background: #383838;
}

QTabBar::tab:selected {
    background: rgba(255, 255, 255, 0.08);
    border-bottom-color: #0f6cbd;
    color: #f3f3f3;
    font-weight: 600;
}

QListWidget, QTreeWidget {
    background: #2b2b2b;
    border: 1px solid #383838;
    border-radius: 7px;
    outline: none;
    padding: 3px;
}

QListWidget::item, QTreeWidget::item {
    border-radius: 6px;
    padding: 5px;
}

QListWidget::item:hover, QTreeWidget::item:hover {
    background: #383838;
}

QListWidget::item:selected, QTreeWidget::item:selected {
    background: #28435c;
    color: #f3f3f3;
}

QListWidget#homeFileList, QListWidget#startFileList {
    background: transparent;
    border: 0;
    padding: 0;
}

QListWidget#homeFileList::item, QListWidget#startFileList::item {
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QToolButton#homeIconBtn {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    border: 0;
    background: transparent;
    border-radius: 6px;
    padding: 0;
}

QToolButton#homeIconBtn:hover {
    background: #383838;
}

QWidget#sidebarHeader {
    background: #292929;
    border-bottom: 1px solid #383838;
    border-right: 1px solid #383838;
}

QToolButton#sidebarTitleBtn {
    border: 0;
    background: transparent;
    font-weight: 600;
    text-align: left;
    padding: 2px 6px;
    min-height: 24px;
}

QToolButton#sidebarTitleBtn:hover {
    background: #383838;
    border-radius: 5px;
}

QToolButton#sidebarCloseButton {
    min-width: 24px;
    max-width: 24px;
    min-height: 24px;
    max-height: 24px;
    border: 0;
    background: transparent;
    border-radius: 5px;
    padding: 0;
}

QToolButton#sidebarCloseButton:hover {
    background: #383838;
}

QListWidget#thumbnailRail {
    background: #292929;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #383838;
    padding: 4px 0;
}

QListWidget#thumbnailRail::item {
    padding: 0;
    margin: 0;
    border: 0;
    background: transparent;
}

QListWidget#searchResultList {
    background: #292929;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #383838;
    padding: 4px;
}

QTreeWidget#bookmarkTree {
    background: #292929;
    border: 0;
    border-radius: 0;
    border-right: 1px solid #383838;
    padding: 5px;
}

QTreeWidget#bookmarkTree::item {
    min-height: 26px;
}

QWidget#searchBar {
    background: #2b2b2b;
    border-bottom: 1px solid #383838;
    border-right: 1px solid #383838;
}

QWidget#searchBar > QToolButton {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    border: 1px solid transparent;
    background: transparent;
    border-radius: 6px;
    padding: 0;
}

QWidget#searchBar > QToolButton:hover {
    background: #383838;
}

QStatusBar {
    background: #292929;
    border-top: 1px solid #383838;
    color: #c7c7c7;
}

QStatusBar::item {
    border: 0;
}

QStatusBar QLineEdit, QStatusBar QSpinBox {
    min-height: 22px;
    max-height: 22px;
    padding: 0 5px;
    background: #2d2d2d;
    border: 1px solid #4a4a4a;
    border-radius: 4px;
}

QStatusBar QLineEdit:hover, QStatusBar QSpinBox:hover {
    border-color: #666666;
}

QStatusBar QLineEdit:focus, QStatusBar QSpinBox:focus {
    border-color: #60b4ff;
}

QWidget#statusZoomBox QToolButton {
    min-width: 22px;
    max-width: 22px;
    min-height: 22px;
    max-height: 22px;
    background: #2d2d2d;
    border: 1px solid #4a4a4a;
    border-radius: 4px;
    color: #f0f0f0;
    padding: 0;
    margin: 0;
}

QWidget#statusZoomBox QToolButton:hover {
    background: #3a3a3a;
    border-color: #6ea8fe;
    color: #9ec5fe;
}

QWidget#statusZoomBox QToolButton:pressed {
    background: #464646;
    border-color: #0f6cbd;
}

QWidget#statusZoomBox QToolButton:disabled {
    background: #262626;
    border-color: #3a3a3a;
    color: #6b6b6b;
}

QWidget[stepperBox="true"] QSpinBox {
    padding: 0 4px;
}

QWidget[stepperBox="true"] QToolButton {
    min-width: 28px;
    max-width: 28px;
    min-height: 28px;
    max-height: 28px;
    background: #2d2d2d;
    border: 1px solid #4a4a4a;
    border-radius: 5px;
    color: #f0f0f0;
    padding: 0;
    margin: 0;
}

QWidget[stepperBox="true"] QToolButton:hover {
    background: #3a3a3a;
    border-color: #6ea8fe;
    color: #9ec5fe;
}

QWidget[stepperBox="true"] QToolButton:pressed {
    background: #464646;
    border-color: #0f6cbd;
}

QWidget[stepperBox="true"] QToolButton:disabled {
    background: #262626;
    border-color: #3a3a3a;
    color: #6b6b6b;
}

QSplitter::handle {
    background: #383838;
}

QSplitter::handle:horizontal {
    width: 1px;
}

QScrollBar:vertical {
    background: transparent;
    width: 12px;
    margin: 2px;
}

QScrollBar::handle:vertical {
    background: #616161;
    min-height: 28px;
    border-radius: 4px;
    margin: 2px;
}

QScrollBar::handle:vertical:hover {
    background: #858585;
}

QScrollBar:horizontal {
    background: transparent;
    height: 12px;
    margin: 2px;
}

QScrollBar::handle:horizontal {
    background: #616161;
    min-width: 28px;
    border-radius: 4px;
    margin: 2px;
}

QScrollBar::handle:horizontal:hover {
    background: #858585;
}

QScrollBar::add-line, QScrollBar::sub-line,
QScrollBar::add-page, QScrollBar::sub-page {
    background: transparent;
    border: 0;
    width: 0;
    height: 0;
}

QToolTip {
    color: #ffffff;
    background: #2b2b2b;
    border: 1px solid #444444;
    padding: 5px;
}
)";

} // namespace

void applyFluentFont(QApplication* app) {
    if (!app) return;
    const QStringList families = QFontDatabase::families();
    const QString family = families.contains(QStringLiteral("Segoe UI Variable Text"))
                                 ? QStringLiteral("Segoe UI Variable Text")
                                 : QStringLiteral("Segoe UI");
    app->setFont(QFont(family, 9));
}

void applyFluentTheme(QApplication* app, bool dark) {
    if (!app) return;
    QPalette pal;
    pal.setColor(QPalette::Window, QColor(dark ? "#202020" : "#f3f3f3"));
    pal.setColor(QPalette::WindowText, QColor(dark ? "#f3f3f3" : "#1f1f1f"));
    pal.setColor(QPalette::Base, QColor(dark ? "#262626" : "#ffffff"));
    pal.setColor(QPalette::AlternateBase, QColor(dark ? "#292929" : "#f7f7f7"));
    pal.setColor(QPalette::Text, QColor(dark ? "#f3f3f3" : "#1f1f1f"));
    pal.setColor(QPalette::Button, QColor(dark ? "#2b2b2b" : "#fbfbfb"));
    pal.setColor(QPalette::ButtonText, QColor(dark ? "#f3f3f3" : "#1f1f1f"));
    pal.setColor(QPalette::Highlight, QColor("#0f6cbd"));
    pal.setColor(QPalette::HighlightedText, QColor("#ffffff"));
    pal.setColor(QPalette::Link, QColor(dark ? "#60b4ff" : "#0f6cbd"));

    const QColor disabledColor(dark ? "#777777" : "#a0a0a0");
    pal.setColor(QPalette::Disabled, QPalette::Text, disabledColor);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, disabledColor);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, disabledColor);

    app->setPalette(pal);
    app->setStyleSheet(QString::fromUtf8(dark ? kDarkStylesheet : kLightStylesheet));
}

void applyWindowDarkTitleBar(QWidget* window, bool dark) {
    if (!window) return;
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return;
    const BOOL value = dark ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Windows 10 2004+ and Windows 11).
    DwmSetWindowAttribute(hwnd, 20, &value, sizeof(value));
}
