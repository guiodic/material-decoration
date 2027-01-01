// SPDX-License-Identifier: GPL-2.0-or-later
#include "MenuTextRenderer.h"

#include <QPainter>
#include <QTest>
#include <QRawFont>

class MenuTextRendererTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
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
