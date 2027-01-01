// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QFont>
#include <QImage>
#include <QRawFont>

namespace Material
{
// Cache only coverage. Foreground, hover background and opacity change independently.
class SubpixelTextRenderer
{
public:
    enum class Role { Menu, Caption };
    explicit SubpixelTextRenderer(Role role = Role::Menu) : m_role(role) {}

    bool draw(QPainter &painter, const QRectF &rect, const QString &label, Qt::Alignment alignment = Qt::AlignCenter);

private:
    struct Glyph {
        bool rasterize(const QRawFont &raw, quint32 id);
        QPointF offset;
        QImage mask;
    };
    void prepare(const QFont &font, const QString &label, qreal scale, Qt::LayoutDirection direction);

    Role m_role;
    qreal m_width = 0;
    QSizeF m_logicalSize;
    Qt::LayoutDirection m_direction = Qt::LayoutDirectionAuto;
    qreal m_scale = 0;
    QFont m_font;
    QString m_label;
    QList<Glyph> m_glyphs;
};
}
