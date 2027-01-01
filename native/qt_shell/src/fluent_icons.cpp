#include "fluent_icons.h"

#include <QApplication>
#include <QBrush>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;

void paintVectorIcon(QPainter* painter, const QRectF& targetRect, const QString& name, const QColor& color) {
    if (!painter || targetRect.width() <= 0.0 || targetRect.height() <= 0.0) return;

    const qreal side = std::min(targetRect.width(), targetRect.height());
    const qreal ox = targetRect.left() + (targetRect.width() - side) * 0.5;
    const qreal oy = targetRect.top() + (targetRect.height() - side) * 0.5;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->translate(ox, oy);
    painter->scale(side / 24.0, side / 24.0);

    const QPen strokePen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    const QPen thinPen(color, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    QColor softFill = color;
    softFill.setAlpha(34);

    painter->setPen(strokePen);
    painter->setBrush(Qt::NoBrush);

    const auto line = [painter](qreal x1, qreal y1, qreal x2, qreal y2) {
        painter->drawLine(QPointF(x1, y1), QPointF(x2, y2));
    };

    if (name == QLatin1String("home")) {
        QPainterPath fillBody;
        fillBody.moveTo(4.0, 10.5);
        fillBody.lineTo(12.0, 4.0);
        fillBody.lineTo(20.0, 10.5);
        fillBody.lineTo(20.0, 19.2);
        fillBody.quadTo(20.0, 20.5, 18.7, 20.5);
        fillBody.lineTo(5.3, 20.5);
        fillBody.quadTo(4.0, 20.5, 4.0, 19.2);
        fillBody.closeSubpath();
        painter->fillPath(fillBody, softFill);

        QPainterPath roof(QPointF(3.0, 11.2));
        roof.lineTo(12.0, 3.8);
        roof.lineTo(21.0, 11.2);
        painter->drawPath(roof);

        QPainterPath walls(QPointF(5.2, 10.2));
        walls.lineTo(5.2, 19.0);
        walls.quadTo(5.2, 20.2, 6.4, 20.2);
        walls.lineTo(17.6, 20.2);
        walls.quadTo(18.8, 20.2, 18.8, 19.0);
        walls.lineTo(18.8, 10.2);
        painter->drawPath(walls);

        QPainterPath door(QPointF(9.6, 20.2));
        door.lineTo(9.6, 14.4);
        door.quadTo(9.6, 13.0, 11.0, 13.0);
        door.lineTo(13.0, 13.0);
        door.quadTo(14.4, 13.0, 14.4, 14.4);
        door.lineTo(14.4, 20.2);
        painter->drawPath(door);
    } else if (name == QLatin1String("open")) {
        QPainterPath folder(QPointF(3.0, 6.6));
        folder.quadTo(3.0, 5.2, 4.4, 5.2);
        folder.lineTo(9.0, 5.2);
        folder.lineTo(11.0, 7.4);
        folder.lineTo(19.4, 7.4);
        folder.quadTo(20.6, 7.4, 20.6, 8.6);
        folder.lineTo(20.6, 10.2);
        folder.lineTo(19.0, 18.4);
        folder.quadTo(18.8, 19.4, 17.7, 19.4);
        folder.lineTo(4.2, 19.4);
        folder.quadTo(3.0, 19.4, 3.0, 18.1);
        folder.closeSubpath();
        painter->fillPath(folder, softFill);

        QPainterPath body(QPointF(3.0, 18.2));
        body.lineTo(3.0, 6.5);
        body.quadTo(3.0, 5.2, 4.3, 5.2);
        body.lineTo(9.0, 5.2);
        body.lineTo(11.0, 7.4);
        body.lineTo(18.6, 7.4);
        body.quadTo(19.8, 7.4, 19.8, 8.6);
        body.lineTo(19.8, 10.3);
        painter->drawPath(body);

        QPainterPath flap(QPointF(3.0, 18.2));
        flap.lineTo(4.9, 11.4);
        flap.quadTo(5.2, 10.4, 6.2, 10.4);
        flap.lineTo(20.1, 10.4);
        flap.quadTo(21.1, 10.4, 20.9, 11.4);
        flap.lineTo(19.2, 18.3);
        flap.quadTo(18.9, 19.3, 17.8, 19.3);
        flap.lineTo(4.1, 19.3);
        flap.quadTo(3.0, 19.3, 3.0, 18.2);
        painter->drawPath(flap);
    } else if (name == QLatin1String("sidebar_left")) {
        painter->fillRect(QRectF(3.3, 4.5, 5.7, 15.0), softFill);
        painter->drawRoundedRect(QRectF(3.0, 4.2, 18.0, 15.6), 2.0, 2.0);
        line(9.0, 4.2, 9.0, 19.8);
        painter->setPen(thinPen);
        line(5.2, 8.2, 6.9, 8.2);
        line(5.2, 11.5, 6.9, 11.5);
        line(5.2, 14.8, 6.9, 14.8);
    } else if (name == QLatin1String("chevron_up")) {
        QPainterPath p(QPointF(5.5, 14.8));
        p.lineTo(12.0, 8.3);
        p.lineTo(18.5, 14.8);
        painter->drawPath(p);
    } else if (name == QLatin1String("chevron_down")) {
        QPainterPath p(QPointF(5.5, 9.2));
        p.lineTo(12.0, 15.7);
        p.lineTo(18.5, 9.2);
        painter->drawPath(p);
    } else if (name == QLatin1String("zoom_in") || name == QLatin1String("zoom_out")) {
        const QRectF lens(3.5, 3.5, 13.0, 13.0);
        painter->setBrush(softFill);
        painter->drawEllipse(lens);
        painter->setBrush(Qt::NoBrush);
        line(14.8, 14.8, 20.4, 20.4);
        QPen symbolPen = strokePen;
        symbolPen.setWidthF(1.95);
        painter->setPen(symbolPen);
        line(6.6, 10.0, 13.4, 10.0);
        if (name == QLatin1String("zoom_in")) {
            line(10.0, 6.6, 10.0, 13.4);
        }
        painter->setPen(strokePen);
    } else if (name == QLatin1String("search")) {
        const QRectF lens(3.4, 3.4, 13.4, 13.4);
        painter->setBrush(softFill);
        painter->drawEllipse(lens);
        painter->setBrush(Qt::NoBrush);
        line(15.0, 15.0, 20.5, 20.5);
    } else if (name == QLatin1String("fit_width")) {
        line(3.2, 4.5, 3.2, 19.5);
        line(20.8, 4.5, 20.8, 19.5);
        line(6.2, 12.0, 17.8, 12.0);
        QPainterPath leftArrow(QPointF(9.0, 9.0));
        leftArrow.lineTo(6.0, 12.0);
        leftArrow.lineTo(9.0, 15.0);
        painter->drawPath(leftArrow);
        QPainterPath rightArrow(QPointF(15.0, 9.0));
        rightArrow.lineTo(18.0, 12.0);
        rightArrow.lineTo(15.0, 15.0);
        painter->drawPath(rightArrow);
    } else if (name == QLatin1String("fit_page")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(7.2, 6.2, 9.6, 11.6), 1.2, 1.2);
        painter->setBrush(Qt::NoBrush);
        line(3.2, 7.2, 3.2, 3.4); line(3.2, 3.4, 7.0, 3.4);
        line(17.0, 3.4, 20.8, 3.4); line(20.8, 3.4, 20.8, 7.2);
        line(3.2, 16.8, 3.2, 20.6); line(3.2, 20.6, 7.0, 20.6);
        line(17.0, 20.6, 20.8, 20.6); line(20.8, 20.6, 20.8, 16.8);
    } else if (name == QLatin1String("actual_size")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.0, 4.8, 18.0, 14.4), 2.2, 2.2);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(thinPen);
        // "1"
        line(6.4, 9.6, 7.8, 8.2);
        line(7.8, 8.2, 7.8, 15.8);
        line(6.3, 15.8, 9.3, 15.8);
        // ":"
        painter->setBrush(color);
        painter->drawEllipse(QRectF(11.3, 9.8, 1.4, 1.4));
        painter->drawEllipse(QRectF(11.3, 13.4, 1.4, 1.4));
        painter->setBrush(Qt::NoBrush);
        // "1"
        line(14.7, 9.6, 16.1, 8.2);
        line(16.1, 8.2, 16.1, 15.8);
        line(14.6, 15.8, 17.6, 15.8);
    } else if (name == QLatin1String("text_select")) {
        QPainterPath topSerif(QPointF(7.6, 4.8));
        topSerif.quadTo(12.0, 5.2, 12.0, 7.6);
        QPainterPath topSerifR(QPointF(16.4, 4.8));
        topSerifR.quadTo(12.0, 5.2, 12.0, 7.6);
        painter->drawPath(topSerif);
        painter->drawPath(topSerifR);

        line(12.0, 7.4, 12.0, 16.6);
        line(9.4, 12.0, 14.6, 12.0);

        QPainterPath botSerif(QPointF(7.6, 19.2));
        botSerif.quadTo(12.0, 18.8, 12.0, 16.4);
        QPainterPath botSerifR(QPointF(16.4, 19.2));
        botSerifR.quadTo(12.0, 18.8, 12.0, 16.4);
        painter->drawPath(botSerif);
        painter->drawPath(botSerifR);
    } else if (name == QLatin1String("hand")) {
        QPainterPath p(QPointF(7.0, 12.4));
        p.lineTo(7.0, 8.2);
        p.cubicTo(7.0, 6.7, 9.0, 6.7, 9.0, 8.2);
        p.lineTo(9.0, 5.4);
        p.cubicTo(9.0, 3.9, 11.0, 3.9, 11.0, 5.4);
        p.lineTo(11.0, 8.2);
        p.lineTo(11.0, 4.5);
        p.cubicTo(11.0, 3.0, 13.1, 3.0, 13.1, 4.5);
        p.lineTo(13.1, 8.2);
        p.lineTo(13.1, 5.6);
        p.cubicTo(13.1, 4.2, 15.1, 4.2, 15.1, 5.7);
        p.lineTo(15.1, 9.2);
        p.cubicTo(15.6, 7.8, 17.6, 8.1, 17.6, 9.7);
        p.lineTo(17.6, 13.8);
        p.cubicTo(17.6, 17.8, 15.0, 20.4, 11.5, 20.4);
        p.cubicTo(8.7, 20.4, 7.1, 18.8, 5.7, 16.5);
        p.lineTo(4.0, 13.8);
        p.cubicTo(3.2, 12.6, 4.7, 11.3, 5.9, 12.4);
        p.lineTo(7.6, 14.2);
        painter->fillPath(p, softFill);
        painter->drawPath(p);
    } else if (name == QLatin1String("star") || name == QLatin1String("star_filled")) {
        QPolygonF poly;
        for (int i = 0; i < 10; ++i) {
            const double angle = (-90.0 + i * 36.0) * kPi / 180.0;
            const double r = (i % 2 == 0) ? 8.8 : 3.9;
            poly.append(QPointF(12.0 + std::cos(angle) * r, 12.3 + std::sin(angle) * r));
        }
        if (name == QLatin1String("star_filled")) {
            painter->setBrush(QBrush(color));
        } else {
            painter->setBrush(softFill);
        }
        painter->drawPolygon(poly);
    } else if (name == QLatin1String("moon")) {
        QPainterPath path(QPointF(15.4, 3.4));
        path.cubicTo(12.0, 4.2, 10.2, 7.1, 10.6, 10.4);
        path.cubicTo(11.0, 14.2, 14.5, 16.7, 18.2, 15.9);
        path.cubicTo(19.2, 15.7, 20.0, 15.3, 20.7, 14.8);
        path.cubicTo(19.4, 19.0, 15.0, 21.6, 10.6, 20.4);
        path.cubicTo(6.2, 19.2, 3.4, 14.6, 4.6, 10.1);
        path.cubicTo(5.8, 5.7, 10.4, 2.8, 15.4, 3.4);
        path.closeSubpath();
        painter->setBrush(softFill);
        painter->drawPath(path);
    } else if (name == QLatin1String("cpu")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(6.2, 6.2, 11.6, 11.6), 1.8, 1.8);
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(QRectF(9.3, 9.3, 5.4, 5.4), 0.9, 0.9);
        painter->setPen(thinPen);
        line(9.0, 3.3, 9.0, 6.2); line(12.0, 3.3, 12.0, 6.2); line(15.0, 3.3, 15.0, 6.2);
        line(9.0, 17.8, 9.0, 20.7); line(12.0, 17.8, 12.0, 20.7); line(15.0, 17.8, 15.0, 20.7);
        line(3.3, 9.0, 6.2, 9.0); line(3.3, 12.0, 6.2, 12.0); line(3.3, 15.0, 6.2, 15.0);
        line(17.8, 9.0, 20.7, 9.0); line(17.8, 12.0, 20.7, 12.0); line(17.8, 15.0, 20.7, 15.0);
    } else if (name == QLatin1String("fullscreen")) {
        line(3.6, 8.6, 3.6, 3.6); line(3.6, 3.6, 8.6, 3.6);
        line(15.4, 3.6, 20.4, 3.6); line(20.4, 3.6, 20.4, 8.6);
        line(3.6, 15.4, 3.6, 20.4); line(3.6, 20.4, 8.6, 20.4);
        line(15.4, 20.4, 20.4, 20.4); line(20.4, 20.4, 20.4, 15.4);
    } else if (name == QLatin1String("close")) {
        line(5.8, 5.8, 18.2, 18.2);
        line(18.2, 5.8, 5.8, 18.2);
    } else if (name == QLatin1String("minus")) {
        QPen p(color, 1.8, Qt::SolidLine, Qt::RoundCap);
        painter->setPen(p);
        line(6.0, 12.0, 18.0, 12.0);
    } else if (name == QLatin1String("plus")) {
        QPen p(color, 1.8, Qt::SolidLine, Qt::RoundCap);
        painter->setPen(p);
        line(6.0, 12.0, 18.0, 12.0);
        line(12.0, 6.0, 12.0, 18.0);
    } else if (name == QLatin1String("copy")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(7.6, 7.2, 12.2, 13.4), 1.8, 1.8);
        painter->setBrush(Qt::NoBrush);
        QPainterPath back(QPointF(7.6, 16.2));
        back.lineTo(5.6, 16.2);
        back.quadTo(4.2, 16.2, 4.2, 14.8);
        back.lineTo(4.2, 4.8);
        back.quadTo(4.2, 3.4, 5.6, 3.4);
        back.lineTo(14.8, 3.4);
        back.quadTo(16.2, 3.4, 16.2, 4.8);
        back.lineTo(16.2, 7.2);
        painter->drawPath(back);
    } else if (name == QLatin1String("delete")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(6.2, 7.2, 11.6, 13.4), 1.6, 1.6);
        painter->setBrush(Qt::NoBrush);
        line(4.4, 6.2, 19.6, 6.2);
        line(8.8, 6.2, 9.6, 3.8);
        line(9.6, 3.8, 14.4, 3.8);
        line(14.4, 3.8, 15.2, 6.2);
        painter->setPen(thinPen);
        line(9.8, 10.2, 9.8, 17.4);
        line(14.2, 10.2, 14.2, 17.4);
    } else if (name == QLatin1String("settings")) {
        painter->setBrush(softFill);
        painter->drawEllipse(QRectF(4.4, 4.4, 15.2, 15.2));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QRectF(8.6, 8.6, 6.8, 6.8));
        for (int angle = 0; angle < 360; angle += 45) {
            const double rad = angle * kPi / 180.0;
            line(12.0 + std::cos(rad) * 7.6, 12.0 + std::sin(rad) * 7.6,
                 12.0 + std::cos(rad) * 9.8, 12.0 + std::sin(rad) * 9.8);
        }
    } else if (name == QLatin1String("recent")) {
        painter->setBrush(softFill);
        painter->drawEllipse(QRectF(4.0, 4.0, 16.0, 16.0));
        painter->setBrush(Qt::NoBrush);
        line(12.0, 7.2, 12.0, 12.2);
        line(12.0, 12.2, 15.8, 14.5);
    } else if (name == QLatin1String("rotate_ccw")) {
        QPainterPath arc;
        arc.moveTo(6.2, 9.2);
        arc.arcTo(QRectF(4.8, 4.8, 14.4, 14.4), 145.0, 260.0);
        painter->drawPath(arc);
        QPainterPath arrow(QPointF(4.6, 5.6));
        arrow.lineTo(5.6, 10.0);
        arrow.lineTo(10.0, 8.8);
        painter->drawPath(arrow);
    } else if (name == QLatin1String("rotate_cw")) {
        QPainterPath arc;
        arc.moveTo(17.8, 9.2);
        arc.arcTo(QRectF(4.8, 4.8, 14.4, 14.4), 35.0, -260.0);
        painter->drawPath(arc);
        QPainterPath arrow(QPointF(19.4, 5.6));
        arrow.lineTo(18.4, 10.0);
        arrow.lineTo(14.0, 8.8);
        painter->drawPath(arrow);
    } else if (name == QLatin1String("two_page")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.2, 4.4, 7.6, 15.2), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(13.2, 4.4, 7.6, 15.2), 1.4, 1.4);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(thinPen);
        line(5.2, 8.5, 8.8, 8.5);
        line(5.2, 12.0, 8.8, 12.0);
        line(15.2, 8.5, 18.8, 8.5);
        line(15.2, 12.0, 18.8, 12.0);
    } else if (name == QLatin1String("presentation")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.2, 4.4, 17.6, 11.8), 1.6, 1.6);
        painter->setBrush(Qt::NoBrush);
        line(12.0, 16.2, 12.0, 19.8);
        line(8.2, 19.8, 15.8, 19.8);
        QPainterPath play(QPointF(10.2, 7.7));
        play.lineTo(15.0, 10.3);
        play.lineTo(10.2, 12.9);
        play.closeSubpath();
        painter->setBrush(color);
        painter->drawPath(play);
    } else if (name == QLatin1String("back")) {
        line(19.0, 12.0, 5.2, 12.0);
        QPainterPath head(QPointF(10.4, 6.8));
        head.lineTo(5.0, 12.0);
        head.lineTo(10.4, 17.2);
        painter->drawPath(head);
    } else if (name == QLatin1String("external")) {
        QPainterPath box(QPointF(11.0, 5.0));
        box.lineTo(5.4, 5.0);
        box.quadTo(4.0, 5.0, 4.0, 6.4);
        box.lineTo(4.0, 18.6);
        box.quadTo(4.0, 20.0, 5.4, 20.0);
        box.lineTo(17.6, 20.0);
        box.quadTo(19.0, 20.0, 19.0, 18.6);
        box.lineTo(19.0, 13.0);
        painter->drawPath(box);
        line(12.2, 11.8, 19.8, 4.2);
        QPainterPath head(QPointF(14.5, 4.2));
        head.lineTo(19.8, 4.2);
        head.lineTo(19.8, 9.5);
        painter->drawPath(head);
    } else if (name == QLatin1String("share")) {
        QPainterPath tray(QPointF(4.4, 12.6));
        tray.lineTo(4.4, 17.6);
        tray.quadTo(4.4, 19.2, 6.0, 19.2);
        tray.lineTo(18.0, 19.2);
        tray.quadTo(19.6, 19.2, 19.6, 17.6);
        tray.lineTo(19.6, 12.6);
        painter->drawPath(tray);
        line(12.0, 14.5, 12.0, 4.4);
        QPainterPath head(QPointF(8.2, 8.2));
        head.lineTo(12.0, 4.4);
        head.lineTo(15.8, 8.2);
        painter->drawPath(head);
    } else if (name == QLatin1String("pages")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(4.2, 6.8, 11.6, 13.4), 1.6, 1.6);
        painter->setBrush(Qt::NoBrush);
        QPainterPath back(QPointF(8.2, 6.8));
        back.lineTo(8.2, 4.8);
        back.quadTo(8.2, 3.6, 9.4, 3.6);
        back.lineTo(18.6, 3.6);
        back.quadTo(19.8, 3.6, 19.8, 4.8);
        back.lineTo(19.8, 16.0);
        back.quadTo(19.8, 17.2, 18.6, 17.2);
        back.lineTo(15.8, 17.2);
        painter->drawPath(back);
    } else if (name == QLatin1String("notes")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(6.0, 4.0, 12.0, 16.0), 1.6, 1.6);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(thinPen);
        line(9.0, 8.5, 15.0, 8.5);
        line(9.0, 12.0, 15.0, 12.0);
        line(9.0, 15.5, 13.0, 15.5);
    } else if (name == QLatin1String("select_all")) {
        QPen dashPen = strokePen;
        dashPen.setStyle(Qt::DashLine);
        painter->setPen(dashPen);
        painter->drawRoundedRect(QRectF(4.0, 4.0, 16.0, 16.0), 2.0, 2.0);
        painter->setPen(thinPen);
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(7.6, 7.6, 8.8, 8.8), 1.2, 1.2);
    } else if (name == QLatin1String("info")) {
        painter->setBrush(softFill);
        painter->drawEllipse(QRectF(3.8, 3.8, 16.4, 16.4));
        painter->setBrush(color);
        painter->drawEllipse(QRectF(11.2, 7.3, 1.6, 1.6));
        painter->setBrush(Qt::NoBrush);
        line(12.0, 11.2, 12.0, 16.6);
    } else if (name == QLatin1String("power")) {
        line(12.0, 4.0, 12.0, 11.2);
        QPainterPath arc;
        arc.moveTo(7.4, 6.8);
        arc.arcTo(QRectF(4.6, 5.4, 14.8, 14.8), 130.0, 280.0);
        painter->drawPath(arc);
    } else if (name == QLatin1String("print")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(4.0, 9.0, 16.0, 8.0), 1.5, 1.5);
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(QRectF(6.5, 4.0, 11.0, 5.0), 1.0, 1.0);
        painter->setBrush(QColor(255, 255, 255, 210));
        painter->drawRoundedRect(QRectF(7.0, 14.0, 10.0, 6.0), 1.0, 1.0);
        painter->setPen(thinPen);
        line(9.0, 16.3, 15.0, 16.3);
        line(9.0, 18.2, 13.5, 18.2);
    } else if (name == QLatin1String("magic_wand")) {
        line(4.5, 19.5, 15.5, 8.5);
        line(12.8, 11.2, 15.5, 8.5);
        // Sparkles
        line(17.5, 4.0, 17.5, 7.0);
        line(16.0, 5.5, 19.0, 5.5);
        line(8.0, 4.5, 8.0, 7.0);
        line(6.75, 5.75, 9.25, 5.75);
        line(19.0, 12.0, 19.0, 14.5);
        line(17.75, 13.25, 20.25, 13.25);
    } else if (name == QLatin1String("scroll_continuous")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(6.0, 3.0, 12.0, 7.0), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(6.0, 14.0, 12.0, 7.0), 1.4, 1.4);
        painter->setBrush(Qt::NoBrush);
        line(12.0, 10.0, 12.0, 14.0);
        line(9.8, 12.2, 12.0, 14.0);
        line(14.2, 12.2, 12.0, 14.0);
    } else if (name == QLatin1String("scroll_single")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(6.5, 4.5, 11.0, 15.0), 1.5, 1.5);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(thinPen);
        line(9.0, 9.5, 15.0, 9.5);
        line(9.0, 12.5, 15.0, 12.5);
        line(9.0, 15.5, 13.0, 15.5);
        // Subtle page step chevrons
        line(3.8, 10.2, 2.4, 12.0);
        line(2.4, 12.0, 3.8, 13.8);
        line(20.2, 10.2, 21.6, 12.0);
        line(21.6, 12.0, 20.2, 13.8);
    } else if (name == QLatin1String("save")) {
        QPainterPath body(QPointF(4.0, 5.2));
        body.quadTo(4.0, 4.0, 5.2, 4.0);
        body.lineTo(16.6, 4.0);
        body.lineTo(20.0, 7.4);
        body.lineTo(20.0, 18.8);
        body.quadTo(20.0, 20.0, 18.8, 20.0);
        body.lineTo(5.2, 20.0);
        body.quadTo(4.0, 20.0, 4.0, 18.8);
        body.closeSubpath();
        painter->fillPath(body, softFill);
        painter->drawPath(body);
        painter->setPen(thinPen);
        painter->drawRoundedRect(QRectF(7.6, 4.0, 7.6, 4.6), 0.6, 0.6);
        line(12.6, 5.5, 12.6, 7.3);
        painter->drawRoundedRect(QRectF(7.0, 12.8, 10.0, 7.2), 1.0, 1.0);
        line(9.2, 15.6, 14.8, 15.6);
        line(9.2, 17.8, 13.2, 17.8);
    } else if (name == QLatin1String("undo")) {
        QPainterPath arc;
        arc.moveTo(5.5, 9.2);
        arc.lineTo(13.8, 9.2);
        arc.cubicTo(18.0, 9.2, 19.6, 11.4, 19.6, 14.0);
        arc.cubicTo(19.6, 16.8, 17.4, 18.8, 14.0, 18.8);
        arc.lineTo(9.0, 18.8);
        painter->drawPath(arc);
        QPainterPath head(QPointF(9.0, 5.6));
        head.lineTo(5.2, 9.2);
        head.lineTo(9.0, 12.8);
        painter->drawPath(head);
    } else if (name == QLatin1String("redo")) {
        QPainterPath arc;
        arc.moveTo(18.5, 9.2);
        arc.lineTo(10.2, 9.2);
        arc.cubicTo(6.0, 9.2, 4.4, 11.4, 4.4, 14.0);
        arc.cubicTo(4.4, 16.8, 6.6, 18.8, 10.0, 18.8);
        arc.lineTo(15.0, 18.8);
        painter->drawPath(arc);
        QPainterPath head(QPointF(15.0, 5.6));
        head.lineTo(18.8, 9.2);
        head.lineTo(15.0, 12.8);
        painter->drawPath(head);
    } else if (name == QLatin1String("edit_text")) {
        QPainterPath penBody(QPointF(5.5, 16.2));
        penBody.lineTo(15.8, 5.9);
        penBody.quadTo(16.9, 4.8, 18.0, 5.9);
        penBody.lineTo(18.8, 6.7);
        penBody.quadTo(19.9, 7.8, 18.8, 8.9);
        penBody.lineTo(8.5, 19.2);
        penBody.lineTo(4.6, 20.0);
        penBody.closeSubpath();
        painter->fillPath(penBody, softFill);
        painter->drawPath(penBody);
        painter->setPen(thinPen);
        line(14.0, 7.7, 16.9, 10.6);
        line(11.5, 19.8, 20.0, 19.8);
    } else if (name == QLatin1String("add_text")) {
        line(4.5, 6.2, 15.5, 6.2);
        line(10.0, 6.2, 10.0, 19.2);
        line(4.5, 6.2, 4.5, 8.5);
        line(15.5, 6.2, 15.5, 8.5);
        line(7.6, 19.2, 12.4, 19.2);
        painter->setPen(thinPen);
        line(18.5, 13.4, 18.5, 19.6);
        line(15.4, 16.5, 21.6, 16.5);
    } else if (name == QLatin1String("crop")) {
        line(7.0, 3.5, 7.0, 17.0);
        line(7.0, 17.0, 20.5, 17.0);
        line(3.5, 7.0, 17.0, 7.0);
        line(17.0, 7.0, 17.0, 20.5);
    } else if (name == QLatin1String("tools")) {
        line(4.0, 7.2, 20.0, 7.2);
        line(4.0, 12.0, 20.0, 12.0);
        line(4.0, 16.8, 20.0, 16.8);
        painter->setBrush(QColor(255, 255, 255));
        if (qApp && qApp->palette().color(QPalette::Window).lightness() < 128) {
            painter->setBrush(QColor(40, 40, 40));
        }
        painter->drawEllipse(QPointF(9.0, 7.2), 2.2, 2.2);
        painter->drawEllipse(QPointF(15.2, 12.0), 2.2, 2.2);
        painter->drawEllipse(QPointF(8.2, 16.8), 2.2, 2.2);
    } else if (name == QLatin1String("ocr")) {
        QPainterPath tl(QPointF(4.0, 8.5));
        tl.lineTo(4.0, 5.2);
        tl.quadTo(4.0, 4.0, 5.2, 4.0);
        tl.lineTo(8.5, 4.0);
        painter->drawPath(tl);
        QPainterPath tr(QPointF(15.5, 4.0));
        tr.lineTo(18.8, 4.0);
        tr.quadTo(20.0, 4.0, 20.0, 5.2);
        tr.lineTo(20.0, 8.5);
        painter->drawPath(tr);
        QPainterPath bl(QPointF(4.0, 15.5));
        bl.lineTo(4.0, 18.8);
        bl.quadTo(4.0, 20.0, 5.2, 20.0);
        bl.lineTo(8.5, 20.0);
        painter->drawPath(bl);
        QPainterPath br(QPointF(15.5, 20.0));
        br.lineTo(18.8, 20.0);
        br.quadTo(20.0, 20.0, 20.0, 18.8);
        br.lineTo(20.0, 15.5);
        painter->drawPath(br);
        painter->setPen(thinPen);
        line(7.4, 9.2, 16.6, 9.2);
        line(7.4, 12.4, 16.6, 12.4);
        line(7.4, 15.6, 13.4, 15.6);
    } else if (name == QLatin1String("signature")) {
        // Signature baseline + flowing stroke + fountain pen nib
        line(3.5, 19.2, 20.5, 19.2);
        QPainterPath sig(QPointF(4.0, 15.5));
        sig.cubicTo(QPointF(5.5, 10.5), QPointF(8.0, 10.8), QPointF(7.6, 15.8));
        sig.cubicTo(QPointF(7.4, 17.5), QPointF(10.0, 13.2), QPointF(11.4, 13.8));
        sig.cubicTo(QPointF(12.2, 14.2), QPointF(11.8, 16.2), QPointF(14.8, 15.5));
        painter->drawPath(sig);

        QPainterPath penBody(QPointF(13.2, 13.0));
        penBody.lineTo(18.6, 5.0);
        penBody.lineTo(20.6, 6.4);
        penBody.lineTo(15.2, 14.4);
        penBody.lineTo(12.5, 15.2);
        penBody.closeSubpath();
        painter->fillPath(penBody, softFill);
        painter->drawPath(penBody);
    } else if (name == QLatin1String("form_field")) {
        QPainterPath box;
        box.addRoundedRect(QRectF(2.8, 6.2, 18.4, 11.6), 2.5, 2.5);
        painter->fillPath(box, softFill);
        painter->drawPath(box);
        painter->setPen(thinPen);
        line(6.8, 9.2, 6.8, 14.8);
        line(5.4, 9.2, 8.2, 9.2);
        line(5.4, 14.8, 8.2, 14.8);
        line(10.4, 12.0, 17.8, 12.0);
    } else if (name == QLatin1String("download")) {
        line(12.0, 4.2, 12.0, 14.8);
        QPainterPath arrow(QPointF(7.6, 10.8));
        arrow.lineTo(12.0, 15.2);
        arrow.lineTo(16.4, 10.8);
        painter->drawPath(arrow);
        QPainterPath tray(QPointF(4.2, 16.0));
        tray.lineTo(4.2, 18.6);
        tray.quadTo(4.2, 19.8, 5.4, 19.8);
        tray.lineTo(18.6, 19.8);
        tray.quadTo(19.8, 19.8, 19.8, 18.6);
        tray.lineTo(19.8, 16.0);
        painter->drawPath(tray);
    } else if (name == QLatin1String("object_select")) {
        QPolygonF arrow;
        arrow << QPointF(5.5, 4.0) << QPointF(5.5, 19.2) << QPointF(9.8, 15.2)
              << QPointF(13.0, 20.4) << QPointF(15.2, 19.2) << QPointF(12.2, 14.2)
              << QPointF(17.8, 14.2);
        painter->setBrush(softFill);
        painter->drawPolygon(arrow);
    } else if (name == QLatin1String("rectangle")) {
        QPainterPath r;
        r.addRoundedRect(QRectF(4.0, 5.5, 16.0, 13.0), 1.8, 1.8);
        painter->fillPath(r, softFill);
        painter->drawPath(r);
    } else if (name == QLatin1String("image")) {
        QPainterPath frame;
        frame.addRoundedRect(QRectF(3.5, 4.5, 17.0, 15.0), 2.0, 2.0);
        painter->fillPath(frame, softFill);
        painter->drawPath(frame);
        painter->setPen(thinPen);
        painter->drawEllipse(QPointF(8.5, 9.2), 1.6, 1.6);
        QPainterPath mtn(QPointF(4.2, 17.5));
        mtn.lineTo(9.4, 12.6);
        mtn.lineTo(13.0, 15.8);
        mtn.lineTo(16.0, 12.8);
        mtn.lineTo(19.8, 17.5);
        painter->drawPath(mtn);
    } else if (name == QLatin1String("thumbnails")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.5, 3.5, 7.2, 7.2), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(13.3, 3.5, 7.2, 7.2), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(3.5, 13.3, 7.2, 7.2), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(13.3, 13.3, 7.2, 7.2), 1.4, 1.4);
    } else if (name == QLatin1String("magnet")) {
        QPainterPath mag;
        mag.moveTo(6.0, 5.5);
        mag.lineTo(6.0, 13.0);
        mag.arcTo(QRectF(6.0, 7.0, 12.0, 12.0), 180.0, 180.0);
        mag.lineTo(18.0, 5.5);
        painter->drawPath(mag);
        line(6.0, 9.0, 9.5, 9.0);
        line(14.5, 9.0, 18.0, 9.0);
    } else if (name == QLatin1String("ruler")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(2.5, 7.5, 19.0, 9.0), 1.6, 1.6);
        line(6.0, 7.5, 6.0, 12.5);
        line(9.0, 7.5, 9.0, 10.6);
        line(12.0, 7.5, 12.0, 13.2);
        line(15.0, 7.5, 15.0, 10.6);
        line(18.0, 7.5, 18.0, 12.5);
    } else if (name == QLatin1String("grid")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.5, 3.5, 17.0, 17.0), 1.8, 1.8);
        line(9.2, 3.5, 9.2, 20.5);
        line(14.8, 3.5, 14.8, 20.5);
        line(3.5, 9.2, 20.5, 9.2);
        line(3.5, 14.8, 20.5, 14.8);
    } else if (name == QLatin1String("help")) {
        painter->setBrush(softFill);
        painter->drawEllipse(QRectF(3.5, 3.5, 17.0, 17.0));
        QPainterPath q;
        q.moveTo(9.5, 9.3);
        q.cubicTo(9.5, 7.6, 10.7, 6.8, 12.0, 6.8);
        q.cubicTo(13.5, 6.8, 14.6, 7.8, 14.6, 9.2);
        q.cubicTo(14.6, 10.7, 13.2, 11.2, 12.4, 12.0);
        q.lineTo(12.0, 13.2);
        painter->drawPath(q);
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawEllipse(QPointF(12.0, 16.4), 1.0, 1.0);
    } else if (name == QLatin1String("license")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(4.5, 3.0, 15.0, 18.0), 1.8, 1.8);
        line(8.0, 7.2, 16.0, 7.2);
        line(8.0, 10.6, 16.0, 10.6);
        line(8.0, 14.0, 12.0, 14.0);
        painter->drawEllipse(QPointF(14.5, 16.0), 2.3, 2.3);
    } else if (name == QLatin1String("update")) {
        QPainterPath topArc;
        topArc.arcMoveTo(QRectF(4.2, 4.2, 15.6, 15.6), 30.0);
        topArc.arcTo(QRectF(4.2, 4.2, 15.6, 15.6), 30.0, 140.0);
        painter->drawPath(topArc);
        line(4.5, 8.8, 5.1, 11.6);
        line(4.5, 8.8, 7.3, 9.5);
        QPainterPath botArc;
        botArc.arcMoveTo(QRectF(4.2, 4.2, 15.6, 15.6), 210.0);
        botArc.arcTo(QRectF(4.2, 4.2, 15.6, 15.6), 210.0, 140.0);
        painter->drawPath(botArc);
        line(19.5, 15.2, 18.9, 12.4);
        line(19.5, 15.2, 16.7, 14.5);
    } else if (name == QLatin1String("compress")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(4.0, 9.5, 16.0, 5.0), 1.2, 1.2);
        line(12.0, 2.5, 12.0, 7.5);
        line(9.3, 5.2, 12.0, 7.7);
        line(14.7, 5.2, 12.0, 7.7);
        line(12.0, 21.5, 12.0, 16.5);
        line(9.3, 18.8, 12.0, 16.3);
        line(14.7, 18.8, 12.0, 16.3);
    } else if (name == QLatin1String("canvas_size")) {
        painter->setBrush(softFill);
        painter->drawRect(QRectF(7.0, 7.0, 10.0, 10.0));
        line(3.5, 7.5, 3.5, 3.5);
        line(3.5, 3.5, 7.5, 3.5);
        line(16.5, 3.5, 20.5, 3.5);
        line(20.5, 3.5, 20.5, 7.5);
        line(3.5, 16.5, 3.5, 20.5);
        line(3.5, 20.5, 7.5, 20.5);
        line(16.5, 20.5, 20.5, 20.5);
        line(20.5, 20.5, 20.5, 16.5);
    } else if (name == QLatin1String("guides")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.5, 4.5, 17.0, 15.0), 1.6, 1.6);
        line(12.0, 4.5, 12.0, 7.2);
        line(12.0, 9.2, 12.0, 11.8);
        line(12.0, 13.8, 12.0, 16.2);
        line(12.0, 18.0, 12.0, 19.5);
        line(6.5, 9.0, 9.8, 9.0);
        line(14.2, 9.0, 17.5, 9.0);
    } else if (name == QLatin1String("watermark")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(4.5, 3.0, 15.0, 18.0), 1.8, 1.8);
        line(7.5, 16.0, 16.5, 8.0);
        line(7.5, 12.2, 12.8, 7.5);
        line(11.2, 16.5, 16.5, 11.8);
    } else if (name == QLatin1String("cache")) {
        painter->setBrush(softFill);
        painter->drawEllipse(QRectF(4.5, 3.8, 15.0, 5.2));
        line(4.5, 6.4, 4.5, 17.2);
        line(19.5, 6.4, 19.5, 17.2);
        QPainterPath midArc;
        midArc.arcMoveTo(QRectF(4.5, 9.2, 15.0, 5.2), 180.0);
        midArc.arcTo(QRectF(4.5, 9.2, 15.0, 5.2), 180.0, 180.0);
        painter->drawPath(midArc);
        QPainterPath botArc;
        botArc.arcMoveTo(QRectF(4.5, 14.6, 15.0, 5.2), 180.0);
        botArc.arcTo(QRectF(4.5, 14.6, 15.0, 5.2), 180.0, 180.0);
        painter->drawPath(botArc);
    } else if (name == QLatin1String("split_h")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.0, 4.0, 18.0, 16.0), 1.8, 1.8);
        line(12.0, 4.0, 12.0, 20.0);
    } else if (name == QLatin1String("split_v")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.0, 4.0, 18.0, 16.0), 1.8, 1.8);
        line(3.0, 12.0, 21.0, 12.0);
    } else if (name == QLatin1String("compare")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(2.8, 4.5, 8.2, 15.0), 1.4, 1.4);
        painter->drawRoundedRect(QRectF(13.0, 4.5, 8.2, 15.0), 1.4, 1.4);
        line(5.2, 9.0, 8.6, 9.0);
        line(5.2, 12.5, 8.6, 12.5);
        line(15.4, 9.0, 18.8, 9.0);
        line(15.4, 12.5, 18.8, 12.5);
        line(15.4, 15.8, 17.6, 15.8);
    } else if (name == QLatin1String("underline")) {
        QPainterPath u;
        u.moveTo(7.0, 4.5);
        u.lineTo(7.0, 12.0);
        u.arcTo(QRectF(7.0, 7.0, 10.0, 10.0), 180.0, 180.0);
        u.lineTo(17.0, 4.5);
        painter->drawPath(u);
        line(5.0, 19.5, 19.0, 19.5);
    } else if (name == QLatin1String("strikeout")) {
        QPainterPath s;
        s.moveTo(16.0, 7.2);
        s.cubicTo(15.2, 4.8, 8.8, 4.8, 8.3, 7.8);
        s.cubicTo(7.8, 10.6, 16.5, 11.4, 16.0, 15.2);
        s.cubicTo(15.4, 18.6, 8.4, 18.8, 7.8, 15.8);
        painter->drawPath(s);
        line(4.0, 12.0, 20.0, 12.0);
    } else if (name == QLatin1String("arrow")) {
        line(5.0, 19.0, 19.0, 5.0);
        line(12.2, 5.0, 19.0, 5.0);
        line(19.0, 5.0, 19.0, 11.8);
    } else if (name == QLatin1String("ink")) {
        QPainterPath p;
        p.moveTo(4.0, 17.0);
        p.cubicTo(7.5, 8.0, 11.0, 20.0, 14.5, 10.5);
        p.cubicTo(16.2, 6.2, 18.5, 8.0, 20.0, 12.0);
        painter->drawPath(p);
    } else if (name == QLatin1String("lock")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(5.0, 10.5, 14.0, 10.0), 2.0, 2.0);
        QPainterPath shackle;
        shackle.moveTo(8.0, 10.5);
        shackle.lineTo(8.0, 7.5);
        shackle.arcTo(QRectF(8.0, 3.5, 8.0, 8.0), 180.0, -180.0);
        shackle.lineTo(16.0, 10.5);
        painter->drawPath(shackle);
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawEllipse(QPointF(12.0, 15.5), 1.3, 1.3);
    } else if (name == QLatin1String("shield")) {
        QPainterPath sh;
        sh.moveTo(12.0, 2.8);
        sh.lineTo(19.5, 6.0);
        sh.lineTo(19.5, 12.0);
        sh.cubicTo(19.5, 16.5, 16.2, 19.6, 12.0, 21.2);
        sh.cubicTo(7.8, 19.6, 4.5, 16.5, 4.5, 12.0);
        sh.lineTo(4.5, 6.0);
        sh.closeSubpath();
        painter->setBrush(softFill);
        painter->drawPath(sh);
        line(8.8, 12.2, 11.2, 14.6);
        line(11.2, 14.6, 15.6, 9.6);
    } else if (name == QLatin1String("redact")) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawRoundedRect(QRectF(3.0, 5.5, 18.0, 13.0), 1.8, 1.8);
        painter->setPen(QPen(QColor(220, 38, 38), 1.8, Qt::SolidLine, Qt::RoundCap));
        line(4.5, 19.5, 19.5, 4.5);
    } else if (name == QLatin1String("image_replace")) {
        painter->setBrush(softFill);
        painter->drawRoundedRect(QRectF(3.0, 4.0, 14.0, 12.0), 1.6, 1.6);
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawEllipse(QPointF(7.0, 8.0), 1.4, 1.4);
        painter->setPen(strokePen);
        line(4.5, 14.0, 8.5, 10.5);
        line(8.5, 10.5, 11.5, 13.0);
        line(11.5, 13.0, 15.0, 9.5);
        // Swap arrows badge bottom-right.
        line(14.0, 18.5, 20.5, 18.5);
        line(18.5, 16.5, 20.5, 18.5);
        line(18.5, 20.5, 20.5, 18.5);
    } else if (name == QLatin1String("bookmark")) {
        QPainterPath bm;
        bm.moveTo(6.0, 3.8);
        bm.lineTo(18.0, 3.8);
        bm.lineTo(18.0, 20.2);
        bm.lineTo(12.0, 15.8);
        bm.lineTo(6.0, 20.2);
        bm.closeSubpath();
        painter->setBrush(softFill);
        painter->drawPath(bm);
    } else if (name == QLatin1String("refresh")) {
        QPainterPath arc;
        arc.arcMoveTo(QRectF(4.8, 4.8, 14.4, 14.4), 45.0);
        arc.arcTo(QRectF(4.8, 4.8, 14.4, 14.4), 45.0, 285.0);
        painter->drawPath(arc);
        line(16.0, 4.2, 17.5, 7.6);
        line(17.5, 7.6, 13.8, 8.2);
    } else if (name == QLatin1String("annotate")) {
        QPainterPath body(QPointF(5.2, 15.0));
        body.lineTo(15.6, 4.6);
        body.quadTo(17.1, 3.1, 18.6, 4.6);
        body.lineTo(19.4, 5.4);
        body.quadTo(20.9, 6.9, 19.4, 8.4);
        body.lineTo(9.0, 18.8);
        body.lineTo(3.8, 20.2);
        body.closeSubpath();
        painter->fillPath(body, softFill);
        painter->drawPath(body);
        painter->setPen(thinPen);
        line(13.6, 6.6, 17.4, 10.4);
        line(5.2, 15.0, 9.0, 18.8);
    }

    painter->restore();
}

class VectorFluentIconEngine : public QIconEngine {
public:
    VectorFluentIconEngine(QString name, QColor overrideColor, int defaultSize)
        : name_(std::move(name))
        , overrideColor_(std::move(overrideColor))
        , defaultSize_(defaultSize) {}

    QIconEngine* clone() const override {
        return new VectorFluentIconEngine(name_, overrideColor_, defaultSize_);
    }

    QSize actualSize(const QSize& size, QIcon::Mode /*mode*/, QIcon::State /*state*/) override {
        return size;
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State /*state*/) override {
        paintVectorIcon(painter, QRectF(rect), name_, resolveColor(mode));
    }

    QPixmap scaledPixmap(
        const QSize& size, QIcon::Mode mode, QIcon::State /*state*/, qreal scale) override {
        const qreal dpr = std::max<qreal>(1.0, scale);
        const int pw = std::max(1, size.width());
        const int ph = std::max(1, size.height());
        QPixmap pm(pw, ph);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);

        QPainter painter(&pm);
        paintVectorIcon(&painter,
                        QRectF(0.0, 0.0, static_cast<qreal>(pw) / dpr, static_cast<qreal>(ph) / dpr),
                        name_, resolveColor(mode));
        painter.end();
        return pm;
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        const qreal dpr = qApp ? std::max<qreal>(1.0, qApp->devicePixelRatio()) : 1.0;
        const int pw = std::max(1, static_cast<int>(std::lround(size.width() * dpr)));
        const int ph = std::max(1, static_cast<int>(std::lround(size.height() * dpr)));
        return scaledPixmap(QSize(pw, ph), mode, state, dpr);
    }

    void virtual_hook(int id, void* data) override {
        if (id == QIconEngine::ScaledPixmapHook && data) {
            auto* arg = static_cast<QIconEngine::ScaledPixmapArgument*>(data);
            arg->pixmap = scaledPixmap(arg->size, arg->mode, arg->state, arg->scale);
            return;
        }
        QIconEngine::virtual_hook(id, data);
    }

private:
    QColor resolveColor(QIcon::Mode mode) const {
        if (overrideColor_.isValid()) {
            QColor c = overrideColor_;
            if (mode == QIcon::Disabled) {
                c.setAlpha(std::max(64, c.alpha() / 3));
            }
            return c;
        }
        const QPalette pal = qApp ? qApp->palette() : QPalette();
        const QPalette::ColorGroup group =
            (mode == QIcon::Disabled) ? QPalette::Disabled : QPalette::Active;
        return pal.color(group, QPalette::ButtonText);
    }

    QString name_;
    QColor overrideColor_;
    int defaultSize_;
};

} // namespace

QIcon fluentIcon(const QString& name, const QColor& overrideColor, int size) {
    return QIcon(new VectorFluentIconEngine(name, overrideColor, size));
}
