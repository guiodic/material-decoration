// SPDX-License-Identifier: GPL-2.0-or-later
#include "MenuTextRenderer.h"

#include <QPainter>
#include <QTextLayout>

namespace Material
{
// A one-pixel LCD fringe can be on either side. Match the center of
// coverage to the ordinary glyph to locate that extra row or column.
static QPointF coverageCenter(const QImage &image)
{
    QPointF moment;
    qreal total = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = image.pixel(x, y);
            const int weight = image.format() == QImage::Format_Alpha8 ? qAlpha(pixel) : qGray(pixel);
            moment += QPointF(x, y) * weight;
            total += weight;
        }
    }
    return total ? moment / total : QPointF();
}

void MenuTextRenderer::prepare(const QFont &font, const QString &label, qreal scale)
{
    m_scale = scale;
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
        auto raw = run.rawFont();
        if (scale != 1) {
            raw.setPixelSize(raw.pixelSize() * scale);
        }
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
            const QSize extra = mask.size() - bounds.size().toSize();
            QPoint fringe(extra.width() / 2, extra.height() / 2);
            if (extra.width() % 2 || extra.height() % 2) {
                const auto gray = raw.alphaMapForGlyph(ids.at(i), QRawFont::PixelAntialiasing);
                fringe = (coverageCenter(mask) - coverageCenter(gray)).toPoint();
            }
            glyphs.append({(positions.at(i) - center) * scale + bounds.topLeft() - fringe, mask});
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

    if (font != m_font || label != m_label || scale != m_scale) {
        prepare(font, label, scale);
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
    const QPointF center = transform.map(rect.center()) - area.topLeft();
    const QRgb color = painter.pen().color().rgba();
    const auto blend = [alpha = qAlpha(color)](int bg, int fg, int coverage) {
        // Both coverage and foreground alpha are in [0, 255].
        const int weight = coverage * alpha;
        return (bg * (65025 - weight) + fg * weight + 32512) / 65025;
    };
    for (const auto &glyph : std::as_const(m_glyphs)) {
        const QPoint pos = (center + glyph.offset).toPoint();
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
