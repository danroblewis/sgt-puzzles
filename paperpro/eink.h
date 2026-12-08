/*
 * eink.h: colour on the reMarkable Paper Pro's colour e-ink (E Ink
 * Gallery 3, "ACeP2" in xochitl's libqsgepaper).
 *
 * The panel shows eight colours per pixel: white, black, and the six
 * corners of the RGB cube (red, yellow, green, cyan, blue, magenta).
 * Every other colour is dithered from those eight: xochitl's colour
 * tables (/usr/share/remarkable/ct33_*.bin, a 33x33x33 RGB lattice of
 * eight cumulative thresholds each) give a pure corner exactly one
 * pigment state and everything else a dither of several. So the solid,
 * saturated, distinct colours are the six corners, and those are the
 * palette here. See ~/remarkable/src/COLOUR-GAMES.md.
 *
 * Slots, in hue order: 0 red, 1 yellow, 2 green, 3 cyan, 4 blue,
 * 5 magenta. Each slot also has a hatch pattern (for any filled shape)
 * and a symbol (for a region with room for one), drawn in black, so
 * colours can be told apart without colour, or in grey mode.
 *
 * Shared, as a copy, by the Puzzles front end and Tincture.
 */
#pragma once
#include <QColor>
#include <QImage>
#include <QBrush>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <cmath>

namespace eink {

static const int NSLOTS = 6;
static const QRgb corner[NSLOTS] = {
    0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF,
};
static const char *const slotName[NSLOTS] = {
    "red", "yellow", "green", "cyan", "blue", "magenta",
};
static inline QColor slotColour(int s) { return QColor::fromRgb(corner[s]); }

/* The grey a slot's colour has, for grey mode (16 e-ink levels). */
static inline QColor slotGrey(int s)
{
    QColor c = slotColour(s);
    int v = (int)std::lround((0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue()) / 17.0) * 17;
    return QColor(v, v, v);
}

/* A black hatch tile for a slot, as a brush with a transparent
 * background: 0 horizontal, 1 dots, 2 vertical, 3 "\", 4 cross,
 * 5 "/". Spacing in pixels; lines 2 px. */
static inline QBrush hatch(int slot, int spacing = 22)
{
    static QBrush cache[NSLOTS];
    static int cachedSpacing[NSLOTS];
    if (slot < 0 || slot >= NSLOTS) return QBrush();
    if (cachedSpacing[slot] == spacing) return cache[slot];
    int n = spacing;
    QImage t(n, n, QImage::Format_ARGB32);
    t.fill(Qt::transparent);
    QPainter p(&t);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::black);
    switch (slot) {
      case 0: p.drawRect(0, n / 2, n, 2); break;
      case 1: p.drawRect(n / 2 - 2, n / 2 - 2, 4, 4); break;
      case 2: p.drawRect(n / 2, 0, 2, n); break;
      case 3: for (int i = 0; i < n; i++) p.drawRect(i, i, 2, 2); break;
      case 4: p.drawRect(0, n / 2, n, 2); p.drawRect(n / 2, 0, 2, n); break;
      case 5: for (int i = 0; i < n; i++) p.drawRect(n - 2 - i, i, 2, 2); break;
    }
    p.end();
    cachedSpacing[slot] = spacing;
    cache[slot] = QBrush(t);
    return cache[slot];
}

/* A black symbol for a slot, centred on c with radius r:
 * 0 disc, 1 triangle, 2 square, 3 diamond, 4 plus, 5 ring. */
static inline void symbol(QPainter &p, int slot, QPointF c, double r,
                          QColor ink = Qt::black)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    switch (slot) {
      case 0: p.drawEllipse(c, r * 0.8, r * 0.8); break;
      case 1: {
        QPolygonF t;
        t << QPointF(c.x(), c.y() - r) << QPointF(c.x() + r * 0.95, c.y() + r * 0.7)
          << QPointF(c.x() - r * 0.95, c.y() + r * 0.7);
        p.drawPolygon(t);
        break;
      }
      case 2: p.drawRect(QRectF(c.x() - r * 0.7, c.y() - r * 0.7, r * 1.4, r * 1.4)); break;
      case 3: {
        QPolygonF d;
        d << QPointF(c.x(), c.y() - r) << QPointF(c.x() + r * 0.75, c.y())
          << QPointF(c.x(), c.y() + r) << QPointF(c.x() - r * 0.75, c.y());
        p.drawPolygon(d);
        break;
      }
      case 4: {
        double w = r * 0.32;
        p.drawRect(QRectF(c.x() - r, c.y() - w, 2 * r, 2 * w));
        p.drawRect(QRectF(c.x() - w, c.y() - r, 2 * w, 2 * r));
        break;
      }
      case 5: {
        QPainterPath ring;
        ring.addEllipse(c, r * 0.85, r * 0.85);
        ring.addEllipse(c, r * 0.45, r * 0.45);
        p.drawPath(ring);
        break;
      }
    }
    p.restore();
}

}  // namespace eink
