// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QFont>
#include <QImage>

namespace Material
{
// Cache only coverage. Foreground, hover background and opacity change independently.
class MenuTextRenderer
{
public:
    bool draw(QPainter &painter, const QRectF &rect, const QString &label);

private:
    struct Glyph {
        QPointF offset;
        QImage mask;
    };
    void prepare(const QFont &font, const QString &label, qreal scale, Qt::LayoutDirection direction);

    Qt::LayoutDirection m_direction = Qt::LayoutDirectionAuto;
    qreal m_scale = 0;
    QFont m_font;
    QString m_label;
    QList<Glyph> m_glyphs;
};
}
