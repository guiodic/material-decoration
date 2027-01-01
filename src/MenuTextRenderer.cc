// SPDX-License-Identifier: GPL-2.0-or-later
#include "MenuTextRenderer.h"

#include <QPainter>
#include <QTextLayout>

namespace Material
{
void MenuTextRenderer::prepare(const QFont &font, const QString &label)
{
    m_font = font;
    m_label = label;
    m_glyphs.clear();

    // TextHideMnemonic removes a single ampersand and displays && literally.
    QString text;
    for (qsizetype i = 0; i < label.size(); ++i) {
        if (label.at(i) == QLatin1Char('&')) {
            ++i;
            if (i == label.size()) {
                break;
            }
        }
        text += label.at(i);
    }

    QTextLayout layout(text, font);
    layout.beginLayout();
    const auto line = layout.createLine();
    layout.endLayout();
    if (!line.isValid()) {
        return;
    }

    const QPointF center(line.naturalTextWidth() / 2, line.height() / 2);
    QList<Glyph> glyphs;
    for (const auto &run : layout.glyphRuns()) {
        const auto raw = run.rawFont();
        const auto ids = run.glyphIndexes();
        const auto positions = run.positions();
        for (qsizetype i = 0; i < ids.size(); ++i) {
            const auto bounds = raw.boundingRect(ids.at(i));
            const auto mask = raw.alphaMapForGlyph(ids.at(i), QRawFont::SubPixelAntialiasing);
            if (mask.isNull() && bounds.isEmpty()) {
                continue;
            }
            if (mask.format() != QImage::Format_RGB32 || (glyphs.isEmpty() && mask.allGray())) {
                return;
            }
            // LCD filtering can add a fringe outside the nominal ink bounds.
            const QPointF origin = bounds.center() - QPointF(mask.width(), mask.height()) / 2;
            glyphs.append({(positions.at(i) - center + origin).toPoint(), mask});
        }
    }
    m_glyphs = std::move(glyphs);
}

bool MenuTextRenderer::draw(QPainter &painter, const QRectF &rect, const QString &label)
{
    const auto transform = painter.deviceTransform();
    const auto scale = transform.m11();
    const auto font = painter.font();
    if (painter.compositionMode() != QPainter::CompositionMode_SourceOver
        || painter.device()->devType() != QInternal::Image || transform.type() > QTransform::TxScale
        || scale <= 0 || !qFuzzyCompare(scale, transform.m22()) || font.underline() || font.overline()
        || font.strikeOut() || (font.styleStrategy() & (QFont::NoAntialias | QFont::NoSubpixelAntialias))
        || label.contains(QLatin1Char('\n')) || label.contains(QLatin1Char('\t'))) {
        return false;
    }

    const auto &target = *static_cast<const QImage *>(painter.device());
    const QRect area = transform.mapRect(rect).toRect().intersected(target.rect());
    if (area.isEmpty()) {
        return false;
    }

    QFont physicalFont(font);
    const qreal size = font.pixelSize() > 0 ? font.pixelSize() : font.pointSizeF() * target.logicalDpiY() / 72;
    physicalFont.setPixelSize(qMax(1, qRound(size * scale)));
    if (physicalFont != m_font || label != m_label) {
        prepare(physicalFont, label);
    }
    if (m_glyphs.isEmpty()) {
        return false;
    }

    // Stage only the ink pixels so a translucent pixel can abort the entire label safely.
    // Repaint through QPainter to preserve its clip and animation opacity.
    QImage result(area.size(), QImage::Format_ARGB32_Premultiplied);
    if (result.isNull()) {
        return false;
    }
    result.fill(Qt::transparent);
    const QPoint center = transform.map(rect.center()).toPoint() - area.topLeft();
    const QRgb color = painter.pen().color().rgba();
    const auto blend = [alpha = qAlpha(color)](int bg, int fg, int coverage) {
        // Both coverage and foreground alpha are in [0, 255].
        const int weight = coverage * alpha;
        return (bg * (65025 - weight) + fg * weight + 32512) / 65025;
    };
    for (const auto &glyph : std::as_const(m_glyphs)) {
        const QPoint pos = center + glyph.offset;
        const QRect ink = glyph.mask.rect().translated(pos).intersected(result.rect());
        for (int y = ink.top(); y <= ink.bottom(); ++y) {
            auto *row = reinterpret_cast<QRgb *>(result.scanLine(y));
            const auto *mask = reinterpret_cast<const QRgb *>(glyph.mask.constScanLine(y - pos.y()));
            for (int x = ink.left(); x <= ink.right(); ++x) {
                const QRgb m = mask[x - pos.x()];
                if (!(m & 0x00ffffff)) {
                    continue;
                }
                const QRgb bg = row[x] ? row[x] : target.pixel(area.left() + x, area.top() + y);
                if (qAlpha(bg) != 255) {
                    return false;
                }
                row[x] = qRgb(blend(qRed(bg), qRed(color), qRed(m)),
                              blend(qGreen(bg), qGreen(color), qGreen(m)),
                              blend(qBlue(bg), qBlue(color), qBlue(m)));
            }
        }
    }
    result.setDevicePixelRatio(scale);
    painter.drawImage(transform.inverted().map(QPointF(area.topLeft())), result);
    return true;
}
}
