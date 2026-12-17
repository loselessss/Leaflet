"""Fluent 스타일의 해상도 독립 선형 아이콘."""

import math


AVAILABLE_ICONS = frozenset({
    "add_file", "ai", "back", "chevron_down", "chevron_up", "close",
    "copy", "delete", "download", "edit", "external", "extract",
    "fit_page", "fit_width", "fullscreen",
    "hand", "help", "highlight", "info", "license", "merge", "new_tab",
    "new_window", "note", "notes", "ocr", "open", "pages", "power",
    "presentation", "print", "recent", "redo", "rotate_ccw", "rotate_cw", "save", "save_as",
    "image", "magnet", "object_select", "rectangle", "search", "select_all", "settings", "sidebar_left", "split", "star", "star_filled",
    "text_select", "two_page", "undo", "update", "zoom_in", "zoom_out", "moon", "magic_wand",
})


# Windows 11의 실제 Segoe Fluent Icons 코드 포인트. 문서 편집 전용처럼
# 시스템 글꼴에 직접 대응하는 기호가 없는 항목만 아래 QPainter 벡터로 그린다.
FLUENT_GLYPHS = {
    "add_file": 0xE710,       # Add
    "ai": 0xE945,             # LightningBolt
    "back": 0xE72B,           # Back
    "chevron_down": 0xE70D,
    "chevron_up": 0xE70E,
    "close": 0xE711,          # Cancel
    "copy": 0xE8C8,
    "delete": 0xE74D,
    "download": 0xE896,
    "edit": 0xE70F,
    "external": 0xE8A7,      # OpenInNewWindow
    "extract": 0xE8AD,       # Go
    "hand": 0xE927,           # Swipe
    "help": 0xE897,
    "highlight": 0xE7E6,
    "info": 0xE946,
    "license": 0xE8A6,        # ProtectedDocument
    "merge": 0xE8B6,          # ImportAll
    "new_tab": 0xE7C3,        # Page
    "new_window": 0xE78B,
    "note": 0xE70B,           # QuickNote
    "notes": 0xE8FD,          # BulletedList
    "ocr": 0xE8FE,            # Scan
    "open": 0xE8E5,           # OpenFile
    "pages": 0xE89A,          # TwoPage
    "power": 0xE7E8,
    "print": 0xE749,
    "recent": 0xE823,
    "redo": 0xE7A6,
    "save": 0xE74E,
    "save_as": 0xE792,
    "search": 0xE721,
    "select_all": 0xE8B3,
    "settings": 0xE713,
    "split": 0xE8A9,          # ViewAll
    "star": 0xE734,
    "star_filled": 0xE735,
    "text_select": 0xE933,    # IBeam
    "undo": 0xE7A7,
    "update": 0xE895,         # Sync
    "zoom_in": 0xE8A3,
    "zoom_out": 0xE71F,
}


_SYSTEM_ICON_FONT = None


def _system_icon_font():
    """설치된 Windows 심볼 글꼴을 한 번만 탐색한다."""
    global _SYSTEM_ICON_FONT
    if _SYSTEM_ICON_FONT is None:
        from PyQt5.QtGui import QFontDatabase

        families = set(QFontDatabase().families())
        if "Segoe Fluent Icons" in families:
            _SYSTEM_ICON_FONT = "Segoe Fluent Icons"
        elif "Segoe MDL2 Assets" in families:
            _SYSTEM_ICON_FONT = "Segoe MDL2 Assets"
        else:
            _SYSTEM_ICON_FONT = ""
    return _SYSTEM_ICON_FONT


def _star_points(QPointF):
    points = []
    for index in range(10):
        angle = math.radians(-90 + index * 36)
        radius = 6.8 if index % 2 == 0 else 3.0
        points.append(QPointF(
            10.0 + math.cos(angle) * radius,
            10.2 + math.sin(angle) * radius))
    return points


def _paint_icon(painter, target_rect, name, color):
    """대상 QPainter에 직접 고해상도 글리프 또는 벡터 아이콘을 그린다."""
    from PyQt5.QtCore import QPointF, QRectF, Qt
    from PyQt5.QtGui import (
        QBrush, QColor, QFont, QPainter, QPainterPath, QPen, QPolygonF,
    )

    rect = QRectF(target_rect)
    side = min(rect.width(), rect.height())
    if side <= 0.0:
        return
    ox = rect.left() + (rect.width() - side) * 0.5
    oy = rect.top() + (rect.height() - side) * 0.5
    square = QRectF(ox, oy, side, side)

    painter.save()
    painter.setRenderHint(QPainter.Antialiasing, True)
    painter.setRenderHint(QPainter.TextAntialiasing, True)
    painter.setRenderHint(QPainter.SmoothPixmapTransform, True)

    qcolor = QColor(color)
    font_family = _system_icon_font()
    codepoint = FLUENT_GLYPHS.get(name)
    if font_family and codepoint is not None:
        font = QFont(font_family)
        font.setStyleStrategy(QFont.PreferAntialias)
        font.setPixelSize(max(1, round(side * 0.80)))
        painter.setFont(font)
        painter.setPen(qcolor)
        painter.drawText(square, Qt.AlignCenter, chr(codepoint))
        painter.restore()
        return

    painter.translate(ox, oy)
    painter.scale(side / 20.0, side / 20.0)
    pen = QPen(qcolor, 1.35, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin)
    painter.setPen(pen)
    painter.setBrush(Qt.NoBrush)

    def line(x1, y1, x2, y2):
        painter.drawLine(QPointF(x1, y1), QPointF(x2, y2))

    if name == "moon":
        path = QPainterPath(QPointF(12.6, 3.1))
        path.cubicTo(10.0, 3.7, 8.6, 6.0, 8.9, 8.5)
        path.cubicTo(9.2, 11.5, 11.9, 13.4, 14.8, 12.9)
        path.cubicTo(15.6, 12.7, 16.3, 12.4, 16.8, 12.0)
        path.cubicTo(15.8, 15.3, 12.4, 17.4, 8.9, 16.4)
        path.cubicTo(5.4, 15.5, 3.3, 11.9, 4.2, 8.4)
        path.cubicTo(5.1, 4.9, 8.7, 2.7, 12.6, 3.1)
        path.closeSubpath()
        painter.drawPath(path)
    elif name == "magic_wand":
        painter.drawPolygon(QPolygonF([QPointF(3.3, 14.7), QPointF(11.4, 6.6),
            QPointF(13.7, 8.9), QPointF(5.6, 17.0)]))
        line(9.5, 8.5, 11.8, 10.8)
        line(6.0, 2.8, 6.0, 6.3)
        line(4.2, 4.5, 7.8, 4.5)
        line(15.4, 2.4, 15.4, 5.8)
        line(13.7, 4.1, 17.1, 4.1)
        line(15.6, 12.1, 15.6, 15.1)
        line(14.1, 13.6, 17.1, 13.6)
    elif name == "open":
        path = QPainterPath(QPointF(3.0, 6.4))
        path.lineTo(7.7, 6.4)
        path.lineTo(9.2, 7.9)
        path.lineTo(17.0, 7.9)
        path.lineTo(15.8, 15.3)
        path.lineTo(3.0, 15.3)
        path.closeSubpath()
        painter.drawPath(path)
        line(3.6, 6.4, 3.6, 4.9)
        line(3.6, 4.9, 8.1, 4.9)
        line(8.1, 4.9, 9.5, 6.4)
    elif name == "back":
        line(12.2, 4.5, 6.8, 10.0)
        line(6.8, 10.0, 12.2, 15.5)
    elif name in ("chevron_up", "chevron_down"):
        if name == "chevron_up":
            line(5.4, 12.2, 10.0, 7.6)
            line(10.0, 7.6, 14.6, 12.2)
        else:
            line(5.4, 7.8, 10.0, 12.4)
            line(10.0, 12.4, 14.6, 7.8)
    elif name == "close":
        line(5.4, 5.4, 14.6, 14.6)
        line(14.6, 5.4, 5.4, 14.6)
    elif name == "hand":
        path = QPainterPath(QPointF(5.9, 10.2))
        path.lineTo(5.9, 7.2)
        path.cubicTo(5.9, 5.9, 7.4, 5.9, 7.4, 7.2)
        path.lineTo(7.4, 5.1)
        path.cubicTo(7.4, 3.8, 9.0, 3.8, 9.0, 5.1)
        path.lineTo(9.0, 7.2)
        path.lineTo(9.0, 4.3)
        path.cubicTo(9.0, 3.1, 10.6, 3.1, 10.6, 4.3)
        path.lineTo(10.6, 7.2)
        path.lineTo(10.6, 5.1)
        path.cubicTo(10.6, 4.0, 12.1, 4.0, 12.1, 5.2)
        path.lineTo(12.1, 7.8)
        path.cubicTo(12.5, 6.7, 14.0, 7.0, 14.0, 8.2)
        path.lineTo(14.0, 11.4)
        path.cubicTo(14.0, 14.7, 12.0, 16.6, 9.4, 16.6)
        path.cubicTo(7.2, 16.6, 6.0, 15.4, 5.0, 13.6)
        path.lineTo(3.7, 11.4)
        path.cubicTo(3.1, 10.5, 4.2, 9.5, 5.1, 10.4)
        path.lineTo(6.4, 11.8)
        painter.drawPath(path)
    elif name == "text_select":
        line(7.2, 5.0, 12.8, 5.0)
        line(10.0, 5.0, 10.0, 15.0)
        line(7.6, 15.0, 12.4, 15.0)
        line(3.4, 6.2, 3.4, 3.4); line(3.4, 3.4, 6.2, 3.4)
        line(13.8, 3.4, 16.6, 3.4); line(16.6, 3.4, 16.6, 6.2)
        line(3.4, 13.8, 3.4, 16.6); line(3.4, 16.6, 6.2, 16.6)
        line(13.8, 16.6, 16.6, 16.6); line(16.6, 16.6, 16.6, 13.8)
    elif name in ("star", "star_filled"):
        polygon = QPolygonF(_star_points(QPointF))
        if name == "star_filled":
            painter.setBrush(QBrush(qcolor))
        painter.drawPolygon(polygon)
    elif name == "search":
        painter.drawEllipse(QRectF(3.3, 3.3, 10.0, 10.0))
        line(11.8, 11.8, 16.6, 16.6)
    elif name in ("add_file", "new_tab"):
        painter.drawRoundedRect(QRectF(4.2, 3.0, 10.2, 14.0), 1.2, 1.2)
        if name == "add_file":
            line(13.8, 12.4, 13.8, 17.4)
            line(11.3, 14.9, 16.3, 14.9)
        else:
            line(7.2, 10.0, 11.4, 10.0)
            line(9.3, 7.9, 9.3, 12.1)
    elif name == "delete":
        painter.drawRoundedRect(QRectF(5.4, 6.4, 9.2, 10.4), 1.2, 1.2)
        line(4.1, 5.2, 15.9, 5.2)
        line(7.4, 5.2, 8.1, 3.3)
        line(8.1, 3.3, 11.9, 3.3)
        line(11.9, 3.3, 12.6, 5.2)
        line(8.3, 8.6, 8.3, 14.2)
        line(11.7, 8.6, 11.7, 14.2)
    elif name == "download":
        line(10.0, 3.0, 10.0, 12.1)
        line(6.6, 8.9, 10.0, 12.3)
        line(10.0, 12.3, 13.4, 8.9)
        path = QPainterPath(QPointF(3.8, 12.9))
        path.lineTo(3.8, 16.2)
        path.lineTo(16.2, 16.2)
        path.lineTo(16.2, 12.9)
        painter.drawPath(path)
    elif name == "external":
        painter.drawRoundedRect(QRectF(3.4, 6.2, 10.4, 10.4), 1.2, 1.2)
        line(9.2, 3.4, 16.6, 3.4)
        line(16.6, 3.4, 16.6, 10.8)
        line(16.6, 3.4, 9.2, 10.8)
    elif name in ("save", "save_as"):
        path = QPainterPath(QPointF(3.4, 3.4))
        path.lineTo(13.8, 3.4)
        path.lineTo(16.6, 6.2)
        path.lineTo(16.6, 16.6)
        path.lineTo(3.4, 16.6)
        path.closeSubpath()
        painter.drawPath(path)
        painter.drawRect(QRectF(6.2, 3.4, 6.8, 4.8))
        painter.drawRoundedRect(QRectF(6.2, 11.0, 7.6, 5.6), 1.0, 1.0)
        if name == "save_as":
            line(12.0, 15.6, 16.8, 10.8)
            line(15.5, 10.2, 17.3, 12.0)
    elif name == "new_window":
        painter.drawRoundedRect(QRectF(5.2, 3.4, 11.4, 11.4), 1.4, 1.4)
        painter.drawRoundedRect(QRectF(3.4, 5.2, 11.4, 11.4), 1.4, 1.4)
        line(8.1, 11.0, 11.9, 11.0)
        line(10.0, 9.1, 10.0, 12.9)
    elif name == "recent":
        painter.drawEllipse(QRectF(3.4, 3.4, 13.2, 13.2))
        line(10.0, 5.8, 10.0, 10.0)
        line(10.0, 10.0, 13.2, 11.9)
        line(3.6, 6.2, 2.3, 4.4)
        line(3.6, 6.2, 5.5, 5.0)
    elif name == "power":
        painter.drawArc(QRectF(3.4, 3.4, 13.2, 13.2), 55 * 16, 250 * 16)
        line(10.0, 3.0, 10.0, 10.0)
    elif name == "print":
        painter.drawRoundedRect(QRectF(3.4, 7.1, 13.2, 7.6), 1.2, 1.2)
        painter.drawRect(QRectF(5.3, 3.0, 9.4, 6.1))
        painter.drawRect(QRectF(5.3, 11.9, 9.4, 5.1))
        painter.drawEllipse(QRectF(13.5, 9.0, 1.2, 1.2))
    elif name in ("undo", "redo"):
        if name == "undo":
            painter.drawArc(QRectF(4.2, 5.2, 12.4, 10.4), 20 * 16, 235 * 16)
            line(4.7, 5.2, 2.9, 9.0)
            line(2.9, 9.0, 6.7, 9.0)
        else:
            painter.drawArc(QRectF(3.4, 5.2, 12.4, 10.4), -75 * 16, 235 * 16)
            line(15.3, 5.2, 17.1, 9.0)
            line(17.1, 9.0, 13.3, 9.0)
    elif name == "copy":
        painter.drawRoundedRect(QRectF(6.1, 5.2, 10.4, 11.4), 1.2, 1.2)
        painter.drawRoundedRect(QRectF(3.4, 2.6, 10.4, 11.4), 1.2, 1.2)
    elif name == "select_all":
        line(3.4, 7.0, 3.4, 3.4); line(3.4, 3.4, 7.0, 3.4)
        line(13.0, 3.4, 16.6, 3.4); line(16.6, 3.4, 16.6, 7.0)
        line(3.4, 13.0, 3.4, 16.6); line(3.4, 16.6, 7.0, 16.6)
        line(13.0, 16.6, 16.6, 16.6); line(16.6, 16.6, 16.6, 13.0)
        painter.drawRoundedRect(QRectF(6.2, 6.2, 7.6, 7.6), 1.0, 1.0)
    elif name == "object_select":
        path = QPainterPath(QPointF(4.4, 3.0))
        path.lineTo(4.4, 14.6)
        path.lineTo(7.5, 11.6)
        path.lineTo(9.9, 16.8)
        path.lineTo(12.2, 15.7)
        path.lineTo(9.8, 10.8)
        path.lineTo(14.3, 10.2)
        path.closeSubpath()
        painter.drawPath(path)
    elif name == "magnet":
        path = QPainterPath(QPointF(3.8, 3.5))
        path.lineTo(3.8, 10.8)
        path.cubicTo(3.8, 18.2, 16.2, 18.2, 16.2, 10.8)
        path.lineTo(16.2, 3.5)
        path.lineTo(12.5, 3.5)
        path.lineTo(12.5, 10.8)
        path.cubicTo(12.5, 13.7, 7.5, 13.7, 7.5, 10.8)
        path.lineTo(7.5, 3.5)
        path.closeSubpath()
        painter.drawPath(path)
        line(3.8, 6.7, 7.5, 6.7)
        line(12.5, 6.7, 16.2, 6.7)
    elif name == "rectangle":
        painter.drawRoundedRect(QRectF(3.4, 4.4, 13.2, 11.2), 1.2, 1.2)
        line(10.0, 6.8, 10.0, 13.2)
        line(6.8, 10.0, 13.2, 10.0)
    elif name == "image":
        painter.drawRoundedRect(QRectF(3.0, 3.5, 14.0, 13.0), 1.2, 1.2)
        painter.drawEllipse(QRectF(5.3, 5.6, 2.2, 2.2))
        path = QPainterPath(QPointF(4.8, 14.2))
        path.lineTo(8.3, 10.4)
        path.lineTo(10.6, 12.4)
        path.lineTo(13.1, 9.6)
        path.lineTo(15.6, 14.2)
        painter.drawPath(path)
    elif name == "edit":
        line(4.2, 15.8, 7.5, 15.0)
        line(7.5, 15.0, 16.0, 6.5)
        line(13.5, 4.0, 16.0, 6.5)
        line(13.5, 4.0, 5.0, 12.5)
        line(5.0, 12.5, 4.2, 15.8)
    elif name == "sidebar_left":
        fill = QColor(qcolor)
        fill.setAlpha(45)
        painter.fillRect(QRectF(3.3, 4.2, 4.4, 11.6), fill)
        painter.drawRoundedRect(QRectF(2.9, 3.9, 14.2, 12.2), 1.3, 1.3)
        line(7.7, 3.9, 7.7, 16.1)
    elif name == "pages":
        painter.drawRoundedRect(QRectF(5.2, 3.0, 10.0, 12.2), 1.2, 1.2)
        painter.drawRoundedRect(QRectF(3.2, 5.2, 10.0, 11.8), 1.2, 1.2)
        line(6.1, 9.1, 10.3, 9.1)
        line(6.1, 12.0, 10.3, 12.0)
    elif name == "two_page":
        painter.drawRoundedRect(QRectF(2.8, 3.6, 6.4, 12.8), 1.1, 1.1)
        painter.drawRoundedRect(QRectF(10.8, 3.6, 6.4, 12.8), 1.1, 1.1)
        line(4.7, 6.6, 7.3, 6.6)
        line(12.7, 6.6, 15.3, 6.6)
    elif name == "fullscreen":
        line(3.5, 7.2, 3.5, 3.5); line(3.5, 3.5, 7.2, 3.5)
        line(12.8, 3.5, 16.5, 3.5); line(16.5, 3.5, 16.5, 7.2)
        line(3.5, 12.8, 3.5, 16.5); line(3.5, 16.5, 7.2, 16.5)
        line(12.8, 16.5, 16.5, 16.5); line(16.5, 16.5, 16.5, 12.8)
    elif name == "presentation":
        painter.drawRoundedRect(QRectF(3.0, 3.4, 14.0, 10.0), 1.1, 1.1)
        line(10.0, 13.4, 10.0, 16.8)
        line(6.7, 16.8, 13.3, 16.8)
        path = QPainterPath(QPointF(8.3, 6.3))
        path.lineTo(12.7, 8.4)
        path.lineTo(8.3, 10.5)
        path.closeSubpath()
        painter.drawPath(path)
    elif name in ("rotate_cw", "rotate_ccw"):
        if name == "rotate_cw":
            painter.drawArc(QRectF(3.4, 3.4, 13.2, 13.2), 25 * 16, 280 * 16)
            line(13.8, 3.8, 16.6, 3.4); line(16.6, 3.4, 16.2, 6.2)
        else:
            painter.drawArc(QRectF(3.4, 3.4, 13.2, 13.2), -125 * 16, 280 * 16)
            line(6.2, 3.8, 3.4, 3.4); line(3.4, 3.4, 3.8, 6.2)
    elif name == "merge":
        painter.drawRoundedRect(QRectF(3.0, 3.4, 5.7, 7.5), 1.0, 1.0)
        painter.drawRoundedRect(QRectF(3.0, 12.0, 5.7, 4.7), 1.0, 1.0)
        painter.drawRoundedRect(QRectF(11.8, 6.2, 5.2, 8.5), 1.0, 1.0)
        line(8.7, 7.1, 11.8, 9.0); line(8.7, 14.3, 11.8, 12.4)
    elif name == "split":
        painter.drawRoundedRect(QRectF(7.1, 3.4, 5.8, 13.2), 1.0, 1.0)
        line(7.1, 10.0, 3.0, 10.0); line(3.0, 10.0, 4.9, 8.1)
        line(3.0, 10.0, 4.9, 11.9)
        line(12.9, 10.0, 17.0, 10.0); line(17.0, 10.0, 15.1, 8.1)
        line(17.0, 10.0, 15.1, 11.9)
    elif name == "extract":
        painter.drawRoundedRect(QRectF(3.4, 3.4, 8.6, 13.2), 1.0, 1.0)
        line(8.2, 10.0, 16.6, 10.0)
        line(16.6, 10.0, 13.8, 7.2); line(16.6, 10.0, 13.8, 12.8)
    elif name == "highlight":
        line(4.2, 14.3, 12.6, 5.9); line(7.3, 15.8, 15.7, 7.4)
        line(12.6, 5.9, 15.7, 7.4); line(4.2, 14.3, 7.3, 15.8)
        line(3.4, 17.0, 14.6, 17.0)
    elif name in ("note", "notes", "license"):
        painter.drawRoundedRect(QRectF(3.8, 3.4, 12.4, 13.2), 1.2, 1.2)
        line(6.6, 7.1, 13.4, 7.1)
        line(6.6, 10.0, 13.4, 10.0)
        if name != "note":
            line(6.6, 12.9, 11.0, 12.9)
    elif name == "ocr":
        line(3.4, 7.1, 3.4, 3.4); line(3.4, 3.4, 7.1, 3.4)
        line(12.9, 3.4, 16.6, 3.4); line(16.6, 3.4, 16.6, 7.1)
        line(3.4, 12.9, 3.4, 16.6); line(3.4, 16.6, 7.1, 16.6)
        line(12.9, 16.6, 16.6, 16.6); line(16.6, 16.6, 16.6, 12.9)
        line(5.3, 10.0, 14.7, 10.0)
    elif name == "ai":
        line(10.0, 2.5, 10.0, 6.7); line(7.9, 4.6, 12.1, 4.6)
        line(4.7, 8.1, 4.7, 11.9); line(2.8, 10.0, 6.6, 10.0)
        line(12.5, 11.0, 12.5, 17.4); line(9.3, 14.2, 15.7, 14.2)
    elif name in ("zoom_in", "zoom_out"):
        painter.drawEllipse(QRectF(3.3, 3.3, 10.0, 10.0))
        line(11.8, 11.8, 16.6, 16.6)
        line(6.1, 8.3, 10.5, 8.3)
        if name == "zoom_in":
            line(8.3, 6.1, 8.3, 10.5)
    elif name in ("fit_page", "fit_width"):
        if name == "fit_width":
            line(3.0, 4.0, 3.0, 16.0)
            line(17.0, 4.0, 17.0, 16.0)
            line(5.4, 10.0, 14.6, 10.0)
            line(5.4, 10.0, 7.8, 7.6); line(5.4, 10.0, 7.8, 12.4)
            line(14.6, 10.0, 12.2, 7.6); line(14.6, 10.0, 12.2, 12.4)
        else:
            painter.drawRoundedRect(QRectF(6.0, 5.2, 8.0, 9.6), 1.0, 1.0)
            line(3.1, 6.4, 3.1, 3.1); line(3.1, 3.1, 6.4, 3.1)
            line(13.6, 3.1, 16.9, 3.1); line(16.9, 3.1, 16.9, 6.4)
            line(3.1, 13.6, 3.1, 16.9); line(3.1, 16.9, 6.4, 16.9)
            line(13.6, 16.9, 16.9, 16.9); line(16.9, 16.9, 16.9, 13.6)
    elif name == "help":
        painter.drawEllipse(QRectF(3.0, 3.0, 14.0, 14.0))
        painter.drawArc(QRectF(7.2, 5.3, 5.6, 5.1), 0, 180 * 16)
        line(10.0, 10.3, 10.0, 12.3)
        painter.drawEllipse(QRectF(9.4, 13.9, 1.2, 1.2))
    elif name == "info":
        painter.drawEllipse(QRectF(3.0, 3.0, 14.0, 14.0))
        painter.drawEllipse(QRectF(9.3, 5.3, 1.4, 1.4))
        line(10.0, 9.0, 10.0, 13.8)
    elif name == "settings":
        painter.drawEllipse(QRectF(7.2, 7.2, 5.6, 5.6))
        painter.drawEllipse(QRectF(3.8, 3.8, 12.4, 12.4))
        for angle in range(0, 360, 45):
            rad = math.radians(angle)
            line(10.0 + math.cos(rad) * 6.2, 10.0 + math.sin(rad) * 6.2,
                 10.0 + math.cos(rad) * 7.8, 10.0 + math.sin(rad) * 7.8)
    elif name == "update":
        painter.drawArc(QRectF(3.4, 3.4, 13.2, 13.2), 35 * 16, 285 * 16)
        line(13.8, 4.0, 16.6, 3.4)
        line(16.6, 3.4, 16.0, 6.2)

    painter.restore()


def _make_vector_icon(name, fixed_color, size):
    from PyQt5.QtCore import QRectF, Qt
    from PyQt5.QtGui import QColor, QIcon, QIconEngine, QPainter, QPalette, QPixmap
    from PyQt5.QtWidgets import QApplication

    class VectorIcon(QIconEngine):
        def __init__(self):
            super().__init__()

        def clone(self):
            return VectorIcon()

        def actualSize(self, requested, mode, state):
            return requested

        def _color(self, mode):
            if fixed_color is not None:
                c = QColor(fixed_color)
                if mode == QIcon.Disabled:
                    c.setAlpha(max(64, c.alpha() // 3))
                return c
            app = QApplication.instance()
            palette = app.palette() if app else QPalette()
            group = QPalette.Disabled if mode == QIcon.Disabled else QPalette.Active
            return palette.color(group, QPalette.ButtonText)

        def paint(self, painter, rect, mode, state):
            _paint_icon(painter, rect, name, self._color(mode))

        def pixmap(self, requested, mode, state):
            app = QApplication.instance()
            dpr = max(1.0, float(app.devicePixelRatio())) if app else 1.0
            pw = max(1, round(requested.width() * dpr))
            ph = max(1, round(requested.height() * dpr))
            return self.scaledPixmap(
                requested.__class__(pw, ph), mode, state, dpr)

        def scaledPixmap(self, requested, mode, state, scale):
            dpr = max(1.0, float(scale))
            pw = max(1, requested.width())
            ph = max(1, requested.height())
            pixmap = QPixmap(pw, ph)
            pixmap.setDevicePixelRatio(dpr)
            pixmap.fill(Qt.transparent)
            painter = QPainter(pixmap)
            _paint_icon(painter, QRectF(0.0, 0.0, pw / dpr, ph / dpr),
                        name, self._color(mode))
            painter.end()
            return pixmap

    return QIcon(VectorIcon())


def fluent_icon(name, color=None, size=20):
    """지정한 이름의 Fluent 선형 QIcon을 고해상도로 그린다."""
    if name not in AVAILABLE_ICONS:
        raise ValueError("알 수 없는 Fluent 아이콘: %s" % name)
    return _make_vector_icon(name, color, size)
