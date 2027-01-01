// SPDX-License-Identifier: GPL-2.0-or-later
#include "MenuTextRenderer.h"

#include <QPainter>
#include <QTest>
#include <QRawFont>

class MenuTextRendererTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void fractionalSpacing()
    {
        Material::MenuTextRenderer renderer;
        QImage target(600, 100, QImage::Format_ARGB32_Premultiplied);
        target.setDevicePixelRatio(1.25);
        target.fill(Qt::white);
        QPainter painter(&target);
        QFont font(QStringLiteral("DejaVu Sans"));
        font.setPixelSize(14);
        painter.setFont(font);
        const QString label = QStringLiteral("Modifica Visualizza Strumenti Impostazioni Aiuto");
        const QRectF rect(0, 0, 480, 40);
        painter.drawText(rect, Qt::AlignCenter | Qt::TextSingleLine, label);
        if (!renderer.draw(painter, rect.translated(0, 40), label)) {
            QSKIP("Subpixel masks unavailable");
        }
        painter.end();

        // LCD fringes may extend the ink by one pixel on each side.
        const auto inkWidth = [&target](int top) {
            int left = target.width();
            int right = -1;
            for (int y = top; y < top + 50; ++y) {
                for (int x = 0; x < target.width(); ++x) {
                    if (qGray(target.pixel(x, y)) < 240) {
                        left = qMin(left, x);
                        right = qMax(right, x);
                    }
                }
            }
            return right - left + 1;
        };
        QVERIFY(qAbs(inkWidth(0) - inkWidth(50)) <= 2);
    }

    void render()
    {
        Material::MenuTextRenderer renderer;
        for (const qreal scale : {1.0, 1.25}) {
            QImage target(200, 50, QImage::Format_ARGB32_Premultiplied);
            target.setDevicePixelRatio(scale);
            QPainter painter(&target);
            QFont font(QStringLiteral("DejaVu Sans"));
            font.setPixelSize(16);
            painter.setFont(font);
            const QRectF rect(4, 4, 140, 32);
            const QString label = QStringLiteral("&File && Edit");
            target.fill(QColor(255, 255, 255, 128));
            const auto before = target.copy();
            QVERIFY(!renderer.draw(painter, rect, label));
            QCOMPARE(target, before);

            font.setPixelSize(qRound(16 * scale));
            const auto raw = QRawFont::fromFont(font);
            const auto id = raw.glyphIndexesForString(QStringLiteral("F")).first();
            const auto mask = raw.alphaMapForGlyph(id, QRawFont::SubPixelAntialiasing);
            const bool lcd = mask.format() == QImage::Format_RGB32 && !mask.allGray();
            for (const auto bg : {Qt::white, Qt::lightGray}) {
                target.fill(bg);
                QCOMPARE(renderer.draw(painter, rect, label), lcd);
                QCOMPARE(!target.allGray(), lcd);
                const auto rendered = target.copy();
                target.fill(bg);
                QCOMPARE(renderer.draw(painter, rect, QStringLiteral("File && Edit")), lcd);
                QCOMPARE(target, rendered);
            }
            font.setStyleStrategy(QFont::NoSubpixelAntialias);
            painter.setFont(font);
            QVERIFY(!renderer.draw(painter, rect, label));
        }
    }
};

QTEST_MAIN(MenuTextRendererTest)
#include "MenuTextRendererTest.moc"
