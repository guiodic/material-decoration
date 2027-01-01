// SPDX-License-Identifier: GPL-2.0-or-later
#include "SubpixelTextRenderer.h"

#include <QPainter>
#include <QTest>
#include <QRawFont>

class MenuTextRendererTest : public QObject
{
    Q_OBJECT
    static bool hasSubpixelMask(const QFont &font)
    {
        const auto raw = QRawFont::fromFont(font);
        const auto id = raw.glyphIndexesForString(QStringLiteral("F")).value(0);
        const auto mask = raw.alphaMapForGlyph(id, QRawFont::SubPixelAntialiasing);
        return id && mask.format() == QImage::Format_RGB32 && !mask.allGray();
    }

private Q_SLOTS:
    void glyphOverhang()
    {
        QFont font(QStringLiteral("DejaVu Sans"));
        font.setPixelSize(22);
        font.setItalic(true);
        if (!hasSubpixelMask(font)) {
            QSKIP("Subpixel masks unavailable");
        }

        using Renderer = Material::SubpixelTextRenderer;
        Renderer renderer(Renderer::Role::Caption);
        QImage target(180, 48, QImage::Format_ARGB32_Premultiplied);
        target.fill(Qt::white);
        const auto blank = target.copy();
        const QRect rect(30, 0, 120, 48);
        const auto paint = [&](QRect box, bool clip, Qt::Alignment alignment = Qt::AlignLeft) {
            target.fill(Qt::white);
            QPainter painter(&target);
            painter.setFont(font);
            if (clip) {
                painter.setClipRect(box);
            }
            const auto text = alignment == Qt::AlignLeft ? QStringLiteral("jazz") : QStringLiteral("off");
            return renderer.draw(painter, box, text, alignment);
        };
        QVERIFY(paint(rect, false));
        const auto full = target.copy();
        const QRect margin(0, 0, rect.left(), target.height());
        QVERIFY(full.copy(margin) != blank.copy(margin));

        QVERIFY(paint(rect, true));
        QCOMPARE(target.copy(margin), blank.copy(margin));
        QCOMPARE(target.copy(rect), full.copy(rect));

        const QRect narrow(30, 0, 16, 48);
        QVERIFY(paint(narrow, false));
        QCOMPARE(target.copy(margin), blank.copy(margin));
        QCOMPARE(target.copy(narrow), full.copy(narrow));
        const QRect right(46, 0, 134, 48);
        QCOMPARE(target.copy(right), blank.copy(right));

        font.setPixelSize(14);
        const QRect trailing(150, 0, 30, 48);
        QVERIFY(paint(rect, false, Qt::AlignRight));
        QVERIFY(target.copy(trailing) != blank.copy(trailing));
        QVERIFY(paint(rect, true, Qt::AlignRight));
        QCOMPARE(target.copy(trailing), blank.copy(trailing));
    }

    void spaceWithNonEmptyBounds()
    {
        QFont font(QStringLiteral("Adwaita Sans"));
        font.setBold(true);
        font.setPixelSize(14);
        if (!hasSubpixelMask(font)) {
            QSKIP("Subpixel masks unavailable");
        }

        using Renderer = Material::SubpixelTextRenderer;
        Renderer renderer(Renderer::Role::Caption);
        QImage target(180, 40, QImage::Format_ARGB32_Premultiplied);
        const auto render = [&](const QString &text) {
            target.fill(Qt::white);
            QPainter painter(&target);
            painter.setFont(font);
            return renderer.draw(painter, target.rect(), text, Qt::AlignLeft);
        };
        QVERIFY(render(QStringLiteral("FF")));
        const auto joined = target.copy();
        QVERIFY(render(QStringLiteral("F F")));
        QVERIFY(!target.allGray());
        QVERIFY(target != joined);
    }

    void backgroundFormats()
    {
        Material::SubpixelTextRenderer renderer;
        QImage pattern(251, 61, QImage::Format_RGB32);
        for (int y = 0; y < pattern.height(); ++y) {
            for (int x = 0; x < pattern.width(); ++x) {
                pattern.setPixel(x, y, qRgb(x, 4 * y, 255 - x));
            }
        }

        const QFont font(QStringLiteral("DejaVu Sans"), 12);
        if (!hasSubpixelMask(font)) {
            QSKIP("Subpixel masks unavailable");
        }

        // RGB888 uses the generic pixel reader and padded rows.
        QImage reference;
        for (auto format : {QImage::Format_RGB888, QImage::Format_ARGB32_Premultiplied,
                            QImage::Format_ARGB32, QImage::Format_RGB32, QImage::Format_RGBA8888}) {
            QImage target = pattern.convertToFormat(format);
            QPainter painter(&target);
            painter.setFont(font);
            painter.translate(13, 7);
            QVERIFY(renderer.draw(painter, QRectF(5, 3, 195, 40), QStringLiteral("File && Edit")));
            painter.end();
            if (reference.isNull()) {
                reference = target.convertToFormat(QImage::Format_RGB32);
                QVERIFY(reference != pattern);
            } else {
                QCOMPARE(target.convertToFormat(QImage::Format_RGB32), reference);
            }
        }
    }

    void sharedGlyphs()
    {
        using Renderer = Material::SubpixelTextRenderer;
        QImage target(400, 80, QImage::Format_ARGB32_Premultiplied);
        auto paint = [&](Renderer &renderer, qreal scale, bool bold) {
            target.setDevicePixelRatio(scale);
            target.fill(Qt::white);
            QPainter painter(&target);
            QFont font(QStringLiteral("DejaVu Sans"));
            font.setPixelSize(16);
            font.setBold(bold);
            painter.setFont(font);
            return renderer.draw(painter, QRectF(0, 0, 200, 40), QStringLiteral("File File"));
        };

        Renderer menu;
        if (!paint(menu, 1, false)) {
            QSKIP("Subpixel masks unavailable");
        }
        const auto original = target.copy();
        Renderer title(Renderer::Role::Caption);
        QVERIFY(paint(title, 1, true));
        QVERIFY(target != original);
        QVERIFY(paint(title, 1.25, false));
        auto scaled = target.copy();
        scaled.setDevicePixelRatio(1);
        QVERIFY(scaled != original);
        QVERIFY(paint(title, 1, false));
        QCOMPARE(target, original);
        QVERIFY(paint(menu, 1, false));
        QCOMPARE(target, original);
    }

    void caption()
    {
        using Renderer = Material::SubpixelTextRenderer;
        Renderer caption(Renderer::Role::Caption);
        Renderer menu;
        QImage target(500, 60, QImage::Format_ARGB32_Premultiplied);
        for (const qreal scale : {1.0, 1.25}) {
            target.setDevicePixelRatio(scale);
            const QRectF rect(4, 0, 390, 40);
            auto paint = [&](Renderer &renderer, const QString &text, Qt::Alignment alignment) {
                target.fill(Qt::white);
                QPainter painter(&target);
                painter.setFont(QFont(QStringLiteral("DejaVu Sans"), 12, QFont::Bold));
                return renderer.draw(painter, rect, text, alignment);
            };
            const QString title = QStringLiteral("File & Edit");
            if (!paint(caption, title, Qt::AlignCenter)) {
                QSKIP("Subpixel masks unavailable");
            }
            const auto centered = target.copy();
            QVERIFY(!centered.allGray());
            QVERIFY(paint(menu, QStringLiteral("File && Edit"), Qt::AlignCenter));
            QCOMPARE(target, centered);
            QVERIFY(paint(caption, title, Qt::AlignLeft));
            QVERIFY(target.copy(0, 0, 140, 60) != centered.copy(0, 0, 140, 60));
            QVERIFY(paint(caption, title, Qt::AlignRight));
            QVERIFY(!target.copy(qRound(300 * scale), 0, 100, 60).allGray());
            QVERIFY(target.copy(0, 0, 140, 60).allGray());
            QVERIFY(paint(caption, QStringLiteral("שלום 123..."), Qt::AlignLeft));
            QVERIFY(!target.copy(0, 0, 140, 60).allGray());
        }
    }

    void fractionalSpacing()
    {
        Material::SubpixelTextRenderer renderer;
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

    void direction()
    {
        Material::SubpixelTextRenderer renderer;
        QImage target(240, 48, QImage::Format_ARGB32_Premultiplied);
        const auto paint = [&](Qt::LayoutDirection direction) {
            target.fill(Qt::white);
            QPainter painter(&target);
            painter.setLayoutDirection(direction);
            painter.setFont(QFont(QStringLiteral("DejaVu Sans"), 12));
            return renderer.draw(painter, target.rect(), QStringLiteral("שלום 123..."));
        };
        if (!paint(Qt::LayoutDirectionAuto)) {
            QSKIP("Subpixel masks unavailable");
        }
        const auto automatic = target.copy();
        QVERIFY(paint(Qt::LeftToRight));
        QVERIFY(target != automatic);
        QVERIFY(paint(Qt::RightToLeft));
        QCOMPARE(target, automatic);
    }

    void fallback()
    {
        Material::SubpixelTextRenderer renderer;
        QImage target(200, 50, QImage::Format_ARGB32_Premultiplied);
        target.fill(Qt::white);
        const auto before = target.copy();
        QPainter painter(&target);
        for (const auto separator : {u'\n', u'\r', u'\t', u'\v', u'\f', u'\u0085', u'\u2028', u'\u2029'}) {
            const QString label = QStringLiteral("File") + QChar(separator) + QStringLiteral("Edit");
            QVERIFY(!renderer.draw(painter, target.rect(), label));
            QCOMPARE(target, before);
        }
        QVERIFY(!renderer.draw(painter, target.rect(), QString(257, QLatin1Char('F'))));
        QCOMPARE(target, before);
        painter.setOpacity(0.5);
        QVERIFY(!renderer.draw(painter, target.rect(), QStringLiteral("File")));
        QCOMPARE(target, before);
    }

    void render()
    {
        Material::SubpixelTextRenderer renderer;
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
            const bool lcd = hasSubpixelMask(font);
            for (const auto bg : {Qt::white, Qt::lightGray}) {
                target.fill(bg);
                const auto blank = target.copy();
                QCOMPARE(renderer.draw(painter, rect, label), lcd);
                if (!lcd) {
                    QCOMPARE(target, blank);
                }
                QCOMPARE(!target.allGray(), lcd);
                const auto rendered = target.copy();
                target.fill(bg);
                QCOMPARE(renderer.draw(painter, rect, QStringLiteral("File && Edit")), lcd);
                QCOMPARE(target, lcd ? rendered : blank);
            }
            font.setStyleStrategy(QFont::NoSubpixelAntialias);
            painter.setFont(font);
            const auto prior = target.copy();
            QVERIFY(!renderer.draw(painter, rect, label));
            QCOMPARE(target, prior);
        }
    }
};

QTEST_MAIN(MenuTextRendererTest)
#include "MenuTextRendererTest.moc"
