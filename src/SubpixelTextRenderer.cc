// SPDX-License-Identifier: GPL-2.0-or-later
#include "SubpixelTextRenderer.h"

#include <QCache>
#include <QPainter>
#include <QTextLayout>
#include <utility>

namespace Material
{
static constexpr qsizetype maxLabelBytes = 256 * 1024;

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

bool SubpixelTextRenderer::Glyph::rasterize(const QRawFont &raw, quint32 id)
{
    const auto bounds = raw.boundingRect(id);
    mask = raw.alphaMapForGlyph(id, QRawFont::SubPixelAntialiasing);
    if (mask.isNull()) {
        // Adwaita Sans Bold can report 1x1 bounds for a blank space.
        // QTextLayout already accounts for its advance. Never match .notdef.
        return bounds.isEmpty() || (id != 0 && raw.glyphIndexesForString(QStringLiteral(" ")).contains(id));
    }
    if (mask.format() != QImage::Format_RGB32 || mask.sizeInBytes() > maxLabelBytes) {
        return false;
    }
    const QSize extra = mask.size() - bounds.size().toSize();
    QPoint fringe(extra.width() / 2, extra.height() / 2);
    if (extra.width() % 2 || extra.height() % 2) {
        const auto gray = raw.alphaMapForGlyph(id, QRawFont::PixelAntialiasing);
        fringe = (coverageCenter(mask) - coverageCenter(gray)).toPoint();
    }
    offset = bounds.topLeft() - fringe;
    return true;
}

void SubpixelTextRenderer::prepare(const QFont &font, const QString &label, qreal scale, Qt::LayoutDirection direction)
{
    m_direction = direction;
    m_scale = scale;
    m_font = font;
    m_label = label;
    m_glyphs.clear();

    // TextHideMnemonic removes a single ampersand and displays && literally.
    QString text;
    for (qsizetype i = 0; i < label.size(); ++i) {
        if (m_role == Role::Menu && label.at(i) == QLatin1Char('&')) {
            ++i;
            if (i == label.size()) {
                break;
            }
        }
        text += label.at(i);
    }

    QTextLayout layout(text, font);
    QTextOption option;
    option.setTextDirection(direction);
    layout.setTextOption(option);
    layout.beginLayout();
    const auto line = layout.createLine();
    layout.endLayout();
    if (!line.isValid() || line.textLength() != text.size()) {
        return;
    }

    m_width = line.naturalTextWidth();
    m_logicalSize = QSizeF(line.horizontalAdvance(), line.height());
    const QPointF center(m_width / 2, line.height() / 2);
    // Bound the masks retained by each renderer independently of label length.
    qsizetype remainingBytes = maxLabelBytes;
    QList<Glyph> glyphs;
    // QRawFont is thread-affine. Key on the original engine and scale since
    // setPixelSize can create a different engine on every layout.
    using Key = std::pair<std::pair<QRawFont, qreal>, quint32>;
    static thread_local QCache<Key, Glyph> cache(2 * 1024 * 1024);
    for (const auto &run : layout.glyphRuns()) {
        const auto fontKey = std::make_pair(run.rawFont(), scale);
        QRawFont raw;
        const auto ids = run.glyphIndexes();
        const auto positions = run.positions();
        for (qsizetype i = 0; i < ids.size(); ++i) {
            const Key key{fontKey, ids.at(i)};
            Glyph glyph;
            if (const auto *cached = cache.object(key)) {
                glyph = *cached;
            } else {
                if (!raw.isValid()) {
                    raw = fontKey.first;
                    if (scale != 1) {
                        raw.setPixelSize(raw.pixelSize() * scale);
                    }
                }
                if (!glyph.rasterize(raw, ids.at(i))) {
                    return;
                }
                // Charge empty glyphs too, so spaces cannot grow the cache unboundedly.
                cache.insert(key, new Glyph(glyph), glyph.mask.sizeInBytes() + sizeof(Key) + sizeof(Glyph));
            }
            if (glyph.mask.isNull()) {
                continue;
            }
            if (glyph.mask.sizeInBytes() > remainingBytes || (glyphs.isEmpty() && glyph.mask.allGray())) {
                return;
            }
            remainingBytes -= glyph.mask.sizeInBytes();
            glyph.offset += (positions.at(i) - center) * scale;
            glyphs.append(std::move(glyph));
        }
    }
    m_glyphs = std::move(glyphs);
}

bool SubpixelTextRenderer::draw(QPainter &painter, const QRectF &rect, const QString &label, Qt::Alignment alignment)
{
    const auto transform = painter.deviceTransform();
    const auto scale = transform.m11();
    const auto font = painter.font();
    // Let Qt composite overlapping glyphs individually during fades.
    if (painter.opacity() != 1 || painter.compositionMode() != QPainter::CompositionMode_SourceOver
        || painter.device()->devType() != QInternal::Image || transform.type() > QTransform::TxScale
        || scale <= 0 || !qFuzzyCompare(scale, transform.m22()) || font.underline() || font.overline()
        || font.strikeOut() || (font.styleStrategy() & (QFont::NoAntialias | QFont::NoSubpixelAntialias))
        || label.size() > 256 || label.contains(QChar::LineSeparator) || label.contains(QChar::ParagraphSeparator)) {
        return false;
    }
    for (const QChar ch : label) {
        if (ch.category() == QChar::Other_Control) {
            return false;
        }
    }

    const auto &target = *static_cast<const QImage *>(painter.device());
    if (rect.isEmpty()) {
        return false;
    }

    if (font != m_font || label != m_label || scale != m_scale || painter.layoutDirection() != m_direction) {
        prepare(font, label, scale, painter.layoutDirection());
    }
    if (m_glyphs.isEmpty()) {
        return false;
    }

    QPointF anchor = rect.center();
    if (!(alignment & Qt::AlignHCenter)) {
        const bool right = alignment.testFlag(Qt::AlignRight) != (m_direction == Qt::RightToLeft);
        // Align the advance, leaving any trailing ink beyond the right edge.
        const qreal left = right ? rect.right() - m_logicalSize.width() : rect.left();
        anchor.setX(left + m_width / 2);
    }
    const QPointF deviceCenter = transform.map(anchor);
    // A short centered caption can occupy only a fraction of a wide title bar.
    QRect inkBounds;
    for (const auto &glyph : std::as_const(m_glyphs)) {
        inkBounds |= glyph.mask.rect().translated((deviceCenter + glyph.offset).toPoint());
    }
    // Like drawText, allow glyph overhang when the logical line fits.
    // The painter still applies its own clip when drawing the result.
    QRect area = inkBounds.intersected(target.rect());
    if (m_logicalSize.width() > rect.width() || m_logicalSize.height() > rect.height()) {
        area &= transform.mapRect(rect).toRect();
    }
    if (area.isEmpty()) {
        return false;
    }

    // Stage only the ink pixels so a translucent pixel can abort the entire label safely.
    // Repaint through QPainter to preserve its clip.
    QImage result(area.size(), QImage::Format_ARGB32_Premultiplied);
    if (result.isNull()) {
        return false;
    }
    result.fill(Qt::transparent);
    // QRgb matches the native word layout of these formats only.
    const auto format = target.format();
    const bool direct = format == QImage::Format_ARGB32_Premultiplied || format == QImage::Format_ARGB32
        || format == QImage::Format_RGB32;
    const QRgb color = painter.pen().color().rgba();
    const auto blend = [alpha = qAlpha(color)](int bg, int fg, int coverage) {
        // Both coverage and foreground alpha are in [0, 255].
        const int weight = coverage * alpha;
        return (bg * (65025 - weight) + fg * weight + 32512) / 65025;
    };
    for (const auto &glyph : std::as_const(m_glyphs)) {
        const QPoint pos = (deviceCenter + glyph.offset).toPoint() - area.topLeft();
        const QRect ink = glyph.mask.rect().translated(pos).intersected(result.rect());
        for (int y = ink.top(); y <= ink.bottom(); ++y) {
            const auto *background = direct
                ? reinterpret_cast<const QRgb *>(target.constScanLine(area.top() + y)) + area.left()
                : nullptr;
            auto *row = reinterpret_cast<QRgb *>(result.scanLine(y));
            const auto *mask = reinterpret_cast<const QRgb *>(glyph.mask.constScanLine(y - pos.y()));
            for (int x = ink.left(); x <= ink.right(); ++x) {
                const QRgb m = mask[x - pos.x()];
                if (!(m & 0x00ffffff)) {
                    continue;
                }
                QRgb bg = row[x];
                if (!bg) {
                    bg = background ? background[x] : target.pixel(area.left() + x, area.top() + y);
                }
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
