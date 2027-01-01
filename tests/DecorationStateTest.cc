// SPDX-License-Identifier: GPL-2.0-or-later
#include "DecorationTestBackend.h"
#include "KConfigSync.h"
#include "../src/kcm/DetectDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>

#include <array>

#include <KConfigGroup>
#include <KDecoration3/DecorationSettings>
#include <KDecoration3/DecorationButton>
#include <KDecoration3/DecorationShadow>
#include <KDecoration3/ScaleHelpers>
#include <KPluginFactory>
#include <KLocalizedString>
#include <KSharedConfig>
#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QHoverEvent>
#include <QPluginLoader>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSignalSpy>
#include <QTest>
#include <QMenu>
#include <QDBusConnection>
#include <QJSEngine>
#include <QUuid>

class TilingAccessWindow : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QUuid internalId READ internalId)
    Q_PROPERTY(bool specialWindow READ specialWindow)
public:
    mutable int propertyReads = 0;
    QUuid internalId() const { ++propertyReads; return id; }
    bool specialWindow() const { ++propertyReads; return false; }
private:
    const QUuid id = QUuid::createUuid();
};

class ExceptionWindow : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString tag MEMBER tag NOTIFY tagChanged)
    Q_PROPERTY(QString windowRole MEMBER role NOTIFY windowRoleChanged)
public:
    QString tag;
    QString role;

    void setWindowTag(MaterialTest::Bridge &bridge, const QString &value)
    {
#if HAVE_KDEC_TAG
        bridge.client->setTag(value);
#else
        Q_UNUSED(bridge)
        setProperty("tag", value);
#endif
    }

Q_SIGNALS:
    void tagChanged();
    void windowRoleChanged();
};

class WindowPicker : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.KWin")
public:
    QVariantMap info;
    int calls = 0;
public Q_SLOTS:
    QVariantMap queryWindowInfo() { ++calls; return info; }
};

class DecorationStateTest : public QObject
{
    Q_OBJECT
    QPluginLoader m_loader;
    KPluginFactory *m_factory = nullptr;

    std::unique_ptr<KDecoration3::Decoration> create(MaterialTest::Bridge &bridge, QObject *owner = nullptr)
    {
        return std::unique_ptr<KDecoration3::Decoration>(m_factory->create<KDecoration3::Decoration>(owner,
            {QVariantMap{{QStringLiteral("bridge"), QVariant::fromValue<KDecoration3::DecorationBridge *>(&bridge)}}}));
    }

    static QImage renderShadow(const std::shared_ptr<KDecoration3::DecorationShadow> &shadow,
                               qreal scale, bool previewSources, const QMarginsF &canvasPadding,
                               Qt::Edges clipEdges = {})
    {
        const auto texture = shadow->shadow();
        const auto split = shadow->innerShadowRect();
        const auto padding = shadow->padding();
        const QSize size(240 + padding.left() + padding.right(), 180 + padding.top() + padding.bottom());
        const QSize canvasSize(240 + canvasPadding.left() + canvasPadding.right(),
                               180 + canvasPadding.top() + canvasPadding.bottom());
        QImage image(canvasSize * scale, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(scale);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        if (clipEdges) {
            const qreal left = clipEdges.testFlag(Qt::LeftEdge) ? canvasPadding.left() : 0;
            const qreal top = clipEdges.testFlag(Qt::TopEdge) ? canvasPadding.top() : 0;
            const qreal right = clipEdges.testFlag(Qt::RightEdge) ? canvasPadding.left() + 240 : canvasSize.width();
            const qreal bottom = clipEdges.testFlag(Qt::BottomEdge) ? canvasPadding.top() + 180 : canvasSize.height();
            painter.setClipRect(QRectF(left, top, right - left, bottom - top));
        }
        painter.translate(canvasPadding.left() - padding.left(), canvasPadding.top() - padding.top());
        const qreal sx[] = {0, split.left(), split.right(), qreal(texture.width())};
        const qreal sy[] = {0, split.top(), split.bottom(), qreal(texture.height())};
        const qreal dx[] = {0, sx[1], size.width() - (sx[3] - sx[2]), qreal(size.width())};
        const qreal dy[] = {0, sy[1], size.height() - (sy[3] - sy[2]), qreal(size.height())};
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) {
                if (x == 1 && y == 1) continue;
                QRectF source(sx[x], sy[y], sx[x + 1] - sx[x], sy[y + 1] - sy[y]);
                // Match PreviewItem::paintShadow's QRect right()/bottom() offsets.
                if (previewSources && x == 2 && y == 1) source.translate(-1, 0);
                if (previewSources && x == 1 && y == 2) source.translate(0, -1);
                painter.drawImage(QRectF(dx[x], dy[y], dx[x + 1] - dx[x], dy[y + 1] - dy[y]), texture, source);
            }
        }
        painter.end();
        return image;
    }

private slots:
    void initTestCase()
    {
        m_loader.setFileName(QString::fromUtf8(MATERIAL_DECORATION_PLUGIN));
        m_factory = qobject_cast<KPluginFactory *>(m_loader.instance());
        QVERIFY2(m_factory, qPrintable(m_loader.errorString()));
    }

    void init()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        config->deleteGroup(QStringLiteral("Windeco"));
        QVERIFY(MaterialTest::syncConfig(config));
    }

    void delayedWindowDetection()
    {
        WindowPicker picker;
        picker.info.insert(QStringLiteral("caption"), QStringLiteral("Settings"));
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject(QStringLiteral("/KWin"), &picker, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(QStringLiteral("org.kde.KWin")));
        const auto cleanup = qScopeGuard([&] {
            bus.unregisterService(QStringLiteral("org.kde.KWin"));
            bus.unregisterObject(QStringLiteral("/KWin"));
        });

        Material::DetectDialog dialog(false, nullptr);
        auto *delay = dialog.findChild<QSpinBox *>();
        auto *detect = dialog.findChild<QPushButton *>(QString(), Qt::FindDirectChildrenOnly);
        auto *buttons = dialog.findChild<QDialogButtonBox *>();
        auto *ok = buttons->button(QDialogButtonBox::Ok);
        QVERIFY(delay && detect);
        QCOMPARE(delay->value(), 0);
        delay->setValue(1);
        dialog.show();
        detect->click();
        buttons->button(QDialogButtonBox::Cancel)->click();
        QVERIFY(delay->isEnabled());
        QTest::qWait(1100);
        QCOMPARE(picker.calls, 0);

        dialog.show();
        detect->click();
        QVERIFY(!delay->isEnabled());
        QVERIFY(!detect->isEnabled());
        QVERIFY(!ok->isEnabled());
        QCOMPARE(dialog.findChild<QLabel *>(QStringLiteral("detectionStatus"))->text(), i18n("Window selection starts in %1 s…", 1));
        QTest::qWait(200);
        QCOMPARE(picker.calls, 0);
        QTRY_VERIFY(ok->isEnabled());
        QCOMPARE(picker.calls, 1);
        QCOMPARE(dialog.caption(), QStringLiteral("Settings"));
        QVERIFY(delay->isEnabled());
        QVERIFY(detect->isEnabled());
        QCOMPARE(delay->value(), 1);
    }

    void detectWindowTag()
    {
        WindowPicker picker;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject(QStringLiteral("/KWin"), &picker, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(QStringLiteral("org.kde.KWin")));
        const auto cleanup = qScopeGuard([&] {
            bus.unregisterService(QStringLiteral("org.kde.KWin"));
            bus.unregisterObject(QStringLiteral("/KWin"));
        });
        const auto id = QUuid::createUuid();
        picker.info = {{QStringLiteral("uuid"), id.toString(QUuid::WithoutBraces)},
                       {QStringLiteral("resourceClass"), QStringLiteral("editor")},
                       {QStringLiteral("caption"), QStringLiteral("Settings")}};
        Material::DetectDialog dialog(true, nullptr);
        auto *ok = dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
        auto *option = dialog.findChild<QCheckBox *>();
        const auto detect = [&](const QString &expected, bool lookupFailed = false) {
            QVERIFY(QMetaObject::invokeMethod(&dialog, "detectWindow"));
            QTRY_VERIFY(ok->isEnabled());
            QCOMPARE(dialog.windowClass(), QStringLiteral("editor"));
            QCOMPARE(dialog.caption(), QStringLiteral("Settings"));
            const auto selection = dialog.selectedTagOrRole();
            QCOMPARE(selection.has_value(), !lookupFailed);
            const auto previous = QStringLiteral("preferences");
            QCOMPARE(selection.value_or(previous), lookupFailed ? previous : QString());
            QCOMPARE(option->isHidden(), expected.isEmpty());
            if (!expected.isEmpty()) {
                option->setChecked(true);
                QCOMPARE(dialog.selectedTagOrRole().value_or(QString()), expected);
            }
        };
        detect({}, true); // No decoration service yet.
        auto *status = dialog.findChild<QLabel *>(QStringLiteral("detectionStatus"));
        QVERIFY(status);
        const auto unavailable = status->text();
        {
            QScopedValueRollback emptyReply(picker.info, QVariantMap{});
            QVERIFY(QMetaObject::invokeMethod(&dialog, "detectWindow"));
            QTRY_VERIFY(dialog.findChild<QPushButton *>(QString(), Qt::FindDirectChildrenOnly)->isEnabled());
            QVERIFY(!ok->isEnabled());
            QCOMPARE(status->text(), i18n("No window was detected. Try again."));
        }
        ExceptionWindow owner;
        owner.setProperty("internalId", id);
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge, &owner);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        detect({});
        const auto title = QStringLiteral("<b>Settings</b> & preferences — a long window title");
        picker.info.insert(QStringLiteral("caption"), title);
        QVERIFY(QMetaObject::invokeMethod(&dialog, "detectWindow"));
        QTRY_VERIFY(ok->isEnabled());
        const auto labels = dialog.findChildren<QLabel *>();
        for (const auto &name : {i18n("Window Class"), i18n("Window Title")}) {
            QLabel *heading = nullptr;
            QLabel *value = nullptr;
            for (auto *label : labels) {
                if (label->text() == name) heading = label;
                if (label->accessibleName() == name) value = label;
            }
            QVERIFY(heading && heading->font().bold());
            QVERIFY(value && value->wordWrap());
            QCOMPARE(value->textFormat(), Qt::PlainText);
            QVERIFY(value->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
            QCOMPARE(value->text(), name == i18n("Window Class") ? dialog.windowClass() : title);
        }
        picker.info.insert(QStringLiteral("caption"), QStringLiteral("Settings"));
        const auto untagged = status->text();
        QVERIFY(untagged != unavailable);
        owner.setWindowTag(bridge, QStringLiteral("preferences"));
        picker.info.insert(QStringLiteral("uuid"), QUuid::createUuid().toString());
        detect({}, true);
        const auto undecorated = status->text();
        QVERIFY(undecorated != untagged);
        QVERIFY(undecorated != unavailable);
        picker.info.insert(QStringLiteral("role"), QStringLiteral("direct-role"));
        detect(QStringLiteral("direct-role"));
        QCOMPARE(status->text(), undecorated);
        Material::DetectDialog titleDialog(false, nullptr);
        QVERIFY(QMetaObject::invokeMethod(&titleDialog, "detectWindow"));
        QTRY_COMPARE(titleDialog.findChild<QLabel *>(QStringLiteral("detectionStatus"))->text(), undecorated);
        picker.info.remove(QStringLiteral("uuid"));
        detect(QStringLiteral("direct-role"));
        QCOMPARE(status->text(), untagged);
        picker.info.remove(QStringLiteral("role"));
        detect({}, true);
        QCOMPARE(status->text(), unavailable);
        picker.info.insert(QStringLiteral("uuid"), id.toString(QUuid::WithoutBraces));
        detect(QStringLiteral("preferences"));
        picker.info.insert(QStringLiteral("role"), QStringLiteral("direct-role"));
        detect(QStringLiteral("direct-role"));
        picker.info.insert(QStringLiteral("tag"), QStringLiteral("direct-tag"));
        detect(QStringLiteral("direct-tag"));
        QCOMPARE(status->text(), untagged);
        decoration.reset();
        detect(QStringLiteral("direct-tag"));
        QCOMPARE(status->text(), undecorated);
        picker.info.remove(QStringLiteral("tag"));
        picker.info.remove(QStringLiteral("role"));
        detect({}, true);
        QCOMPARE(status->text(), undecorated);
    }

    void inactiveTilingAccess_data()
    {
        QTest::addColumn<bool>("longPress");
        QTest::addColumn<bool>("hoverPopup");
        QTest::addColumn<bool>("scriptAvailable");
        QTest::newRow("disabled") << false << false << true;
        QTest::newRow("tooltip-without-script") << true << false << false;
        QTest::newRow("hover-without-script") << false << true << false;
        QTest::newRow("tooltip-with-script") << true << false << true;
    }

    void inactiveTilingAccess()
    {
        QFETCH(bool, longPress);
        QFETCH(bool, hoverPopup);
        QFETCH(bool, scriptAvailable);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("RememberWindowState", false);
        group.writeEntry("LongPressEnabled", longPress);
        group.writeEntry("TilingPopupHoverEnabled", hoverPopup);
        group.writeEntry("TilingPopupHoverDelay", 500);
        QVERIFY(MaterialTest::syncConfig(config));

        QObject scripting;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject(QStringLiteral("/Scripting"), &scripting));
        const auto unregister = qScopeGuard([&] { bus.unregisterObject(QStringLiteral("/Scripting")); });
        QJSEngine engine(&scripting);
        const auto result = engine.evaluate(QStringLiteral(
            "var lookups = 0; Object.defineProperty(this, 'materialTiling', {get: function() {"
            "++lookups; return %1; }});").arg(scriptAvailable ? QStringLiteral("function() { return []; }") : QStringLiteral("undefined")));
        QVERIFY(!result.isError());
        TilingAccessWindow owner;
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge, &owner);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        bridge.options->rightButtons = {KDecoration3::DecorationButtonType::Maximize};
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());
        QCoreApplication::processEvents();
        QCOMPARE(owner.propertyReads, 0);
        QCOMPARE(engine.globalObject().property("lookups").toInt(), 0);
        const auto buttons = decoration->findChildren<KDecoration3::DecorationButton *>();
        QCOMPARE(buttons.size(), 1);
        auto *button = buttons.first();
        QHoverEvent hover(QEvent::HoverEnter, button->geometry().center(), button->geometry().center(), QPointF(-1, -1));
        QCoreApplication::sendEvent(button, &hover);
        QVERIFY(button->isHovered());
        if (longPress || hoverPopup) {
            QTRY_VERIFY(engine.globalObject().property("lookups").toInt() > 0);
        } else {
            QTest::qWait(600);
            QCOMPARE(engine.globalObject().property("lookups").toInt(), 0);
        }
        if (scriptAvailable && longPress) QVERIFY(owner.propertyReads > 0);
        else QCOMPARE(owner.propertyReads, 0);
    }

    void classWithTagOrRole()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        config->group(QStringLiteral("Windeco")).writeEntry("CornerRadius", 8);
        auto exception = config->group(QStringLiteral("Windeco Exception 0"));
        exception.writeEntry("ExceptionPattern", "editor");
        exception.writeEntry("ExceptionType", 1);
        exception.writeEntry("ExceptionTagOrRole", "preferences");
        exception.writeEntry("Mask", 1 << 4); // SquareCorners
        exception.writeEntry("SquareCorners", true);
        QVERIFY(MaterialTest::syncConfig(config));
        const auto cleanup = qScopeGuard([&] {
            exception.deleteGroup();
            MaterialTest::syncConfig(config);
        });

        ExceptionWindow owner;
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge, &owner);
        QVERIFY(decoration);
        bridge.client->classText = QStringLiteral("editor Editor");
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        const auto square = [&] {
            decoration->apply(decoration->nextState()->clone());
            return decoration->currentState()->borderRadius() == KDecoration3::BorderRadius();
        };
        QVERIFY(!square());
        owner.setWindowTag(bridge, QStringLiteral("preferences"));
        QVERIFY(square());
        owner.setWindowTag(bridge, QStringLiteral("Preferences"));
        QVERIFY(!square());
        owner.setWindowTag(bridge, QString());
        QVERIFY(!square());
#if HAVE_KDEC_TAG
        // A pre-V5 compositor only notifies the parent property.
        owner.setProperty("tag", QStringLiteral("preferences"));
        QVERIFY(square());
        owner.setProperty("tag", QString());
        QVERIFY(!square());
#endif
        owner.setProperty("windowRole", QStringLiteral("preferences"));
        QVERIFY(square());
        bridge.client->classText = QStringLiteral("other");
        Q_EMIT decoration->settings()->reconfigured();
        QVERIFY(!square());
    }

    void shadowReuse_data()
    {
        QTest::addColumn<qreal>("scale");
        QTest::addColumn<int>("radius");
        for (qreal scale : {1.0, 1.25}) {
            for (int radius : {0, 6, 16}) {
                QTest::newRow(qPrintable(QStringLiteral("scale-%1-radius-%2").arg(scale).arg(radius))) << scale << radius;
            }
        }
    }

    void shadowReuse()
    {
        QFETCH(qreal, scale);
        QFETCH(int, radius);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("CornerRadius", radius);
        group.writeEntry("SquareCornersTiled", true);
        group.writeEntry("ShadowSize", 2);
        auto exception = config->group(QStringLiteral("Windeco Exception 0"));
        exception.writeEntry("ExceptionPattern", "Square window");
        exception.writeEntry("ExceptionType", 0);
        exception.writeEntry("Mask", 1 << 4); // SquareCorners
        exception.writeEntry("SquareCorners", true);
        QVERIFY(MaterialTest::syncConfig(config));

        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->outputScale = scale;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());
        const auto shadow = decoration->shadow();
        QVERIFY(shadow);
        const auto rounded = decoration->currentState()->borderRadius();
        std::shared_ptr<KDecoration3::DecorationShadow> squareShadow;
        const auto checkSquare = [&](bool screenAttached = false) {
            decoration->apply(decoration->nextState()->clone());
            QVERIFY(decoration->currentState()->borderRadius() == KDecoration3::BorderRadius());
            QVERIFY(decoration->shadow());
            if (screenAttached) {
                QVERIFY(decoration->shadow() != shadow);
                return;
            }
            if (squareShadow) {
                QCOMPARE(decoration->shadow(), squareShadow);
            } else {
                squareShadow = decoration->shadow();
            }
            QCOMPARE(squareShadow == shadow, radius == 0);
        };
        bridge.client->screenEdges = Qt::LeftEdge | Qt::TopEdge | Qt::BottomEdge;
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged(bridge.client->screenEdges);
        checkSquare(true);
        bridge.client->screenEdges = {};
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged({});
        QCOMPARE(decoration->shadow(), shadow);
        bridge.client->maximizedHorizontal = true;
        bridge.client->maximizedVertical = true;
        Q_EMIT decoration->window()->maximizedChanged(true);
        checkSquare();
        bridge.client->maximizedHorizontal = false;
        bridge.client->maximizedVertical = false;
        Q_EMIT decoration->window()->maximizedChanged(false);
        QCOMPARE(decoration->shadow(), shadow);
        bridge.client->captionText = QStringLiteral("Square window");
        Q_EMIT decoration->window()->captionChanged(bridge.client->captionText);
        checkSquare();
        bridge.client->captionText.clear();
        Q_EMIT decoration->window()->captionChanged(bridge.client->captionText);
        decoration->apply(decoration->nextState()->clone());
        QVERIFY(decoration->currentState()->borderRadius() == rounded);
        QCOMPARE(decoration->shadow(), shadow);
        group.writeEntry("CornerRadius", radius == 16 ? 6 : 16);
        QVERIFY(MaterialTest::syncConfig(config));
        Q_EMIT decoration->settings()->reconfigured();
        QVERIFY(decoration->shadow() != shadow);
        group.writeEntry("CornerRadius", radius);
        QVERIFY(MaterialTest::syncConfig(config));
        Q_EMIT decoration->settings()->reconfigured();
        QCOMPARE(decoration->shadow(), shadow);
        config->deleteGroup(QStringLiteral("Windeco Exception 0"));
        QVERIFY(MaterialTest::syncConfig(config));
    }

    void shadowScreenEdges_data()
    {
        QTest::addColumn<int>("mask");
        QTest::addColumn<qreal>("scale");
        for (int mask = 0; mask < 16; ++mask) {
            for (qreal scale : {1.0, 1.25}) {
                QTest::newRow(qPrintable(QStringLiteral("edges-%1-scale-%2").arg(mask).arg(scale))) << mask << scale;
            }
        }
    }

    void shadowScreenEdges()
    {
        QFETCH(int, mask);
        QFETCH(qreal, scale);
        const auto edges = Qt::Edges::fromInt(mask);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("ShadowSize", 2);
        group.writeEntry("SquareCornersTiled", false);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->outputScale = scale;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        const auto full = decoration->shadow();
        QVERIFY(full);
        const QImage fullImage = full->shadow();

        MaterialTest::Bridge otherBridge;
        auto other = create(otherBridge);
        QVERIFY(other);
        otherBridge.client->outputScale = scale;
        other->create();
        other->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&otherBridge));
        QVERIFY(other->init());
        QCOMPARE(other->shadow(), full);

        bridge.client->screenEdges = edges;
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged(edges);
        const auto clipped = decoration->shadow();
        if (mask == 15) {
            QVERIFY(!clipped);
        } else {
            QVERIFY(clipped);
            QCOMPARE(clipped == full, mask == 0);
            const auto padding = clipped->padding();
            QCOMPARE(padding.left(), edges.testFlag(Qt::LeftEdge) ? 0 : full->paddingLeft());
            QCOMPARE(padding.top(), edges.testFlag(Qt::TopEdge) ? 0 : full->paddingTop());
            QCOMPARE(padding.right(), edges.testFlag(Qt::RightEdge) ? 0 : full->paddingRight());
            QCOMPARE(padding.bottom(), edges.testFlag(Qt::BottomEdge) ? 0 : full->paddingBottom());
        }
        // A clipped variant must not alter another window's shared full shadow.
        QCOMPARE(other->shadow(), full);
        QCOMPARE(full->shadow(), fullImage);
        bridge.client->screenEdges = {};
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged({});
        QCOMPARE(decoration->shadow(), full);
        bridge.client->screenEdges = edges;
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged(edges);
        QCOMPARE(decoration->shadow(), clipped);
    }

    void snappedShadowMatchesScreenClip_data()
    {
        QTest::addColumn<int>("mask");
        QTest::addColumn<int>("radius");
        QTest::addColumn<qreal>("scale");
        for (int mask = 0; mask < 15; ++mask) {
            for (int radius : {0, 6, 16}) {
                for (qreal scale : {1.0, 1.25}) {
                    QTest::newRow(qPrintable(QStringLiteral("edges-%1-radius-%2-scale-%3").arg(mask).arg(radius).arg(scale)))
                        << mask << radius << scale;
                }
            }
        }
    }

    void snappedShadowMatchesScreenClip()
    {
        QFETCH(int, mask);
        QFETCH(int, radius);
        QFETCH(qreal, scale);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("ShadowSize", 2);
        group.writeEntry("CornerRadius", radius);
        group.writeEntry("SquareCornersTiled", false);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->outputScale = scale;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        const auto full = decoration->shadow();
        QVERIFY(full);
        const auto edges = Qt::Edges::fromInt(mask);
        // Compare at texture resolution; independently resizing raster tiles can
        // introduce sampling differences at fractional scales. The window scale
        // still exercises pixel-snapped corner radii during shadow generation.
        const auto expected = renderShadow(full, 1, false, full->padding(), edges);
        bridge.client->screenEdges = edges;
        Q_EMIT decoration->window()->adjacentScreenEdgesChanged(edges);
        const auto clipped = decoration->shadow();
        QVERIFY(clipped);
        const auto actual = renderShadow(clipped, 1, false, full->padding());
        QCOMPARE(actual, expected);
    }

    void shadedShadowKeepsBottomEdge()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        config->group(QStringLiteral("Windeco")).writeEntry("ShadowSize", 2);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->screenEdges = Qt::LeftEdge | Qt::TopEdge | Qt::BottomEdge;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        const auto tiled = decoration->shadow();
        QVERIFY(tiled);
        QCOMPARE(tiled->paddingBottom(), 0);
        bridge.client->shaded = true;
        Q_EMIT decoration->window()->shadedChanged(true);
        const auto shaded = decoration->shadow();
        QVERIFY(shaded);
        QVERIFY(!shaded->bottomGeometry().isEmpty());
        QVERIFY(shaded->paddingBottom() > 0);
        QCOMPARE(shaded->paddingLeft(), 0);
        QCOMPARE(shaded->paddingTop(), 0);
        bridge.client->shaded = false;
        Q_EMIT decoration->window()->shadedChanged(false);
        QCOMPARE(decoration->shadow(), tiled);
    }

    void shadowCacheEviction()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        const auto select = [&](int variant, int preset = 2) {
            group.writeEntry("ShadowSize", preset);
            group.writeEntry("ShadowColor", QColor(40 + variant, 50, 60));
            QVERIFY(MaterialTest::syncConfig(config));
            Q_EMIT decoration->settings()->reconfigured();
        };
        std::array<std::shared_ptr<KDecoration3::DecorationShadow>, 8> shadows;
        for (int i = 0; i < int(shadows.size()); ++i) {
            select(i);
            shadows[i] = decoration->shadow();
            QVERIFY(shadows[i]);
        }

        // Disabled shadows must not occupy entries or evict real textures.
        for (int i = 0; i < 9; ++i) {
            select(i, 0);
            QVERIFY(!decoration->shadow());
        }
        select(0);
        QCOMPARE(decoration->shadow(), shadows[0]);

        // Reusing the oldest entry makes variant 1 the eviction candidate.
        select(8);
        QVERIFY(decoration->shadow());
        select(0);
        QCOMPARE(decoration->shadow(), shadows[0]);
        for (int i = 2; i < int(shadows.size()); ++i) {
            select(i);
            QCOMPARE(decoration->shadow(), shadows[i]);
        }
        select(1);
        QVERIFY(decoration->shadow());
        QVERIFY(decoration->shadow() != shadows[1]);
    }

    void previewShadowTileContinuity_data()
    {
        QTest::addColumn<int>("mask");
        for (int mask = 0; mask < 16; ++mask) {
            QTest::newRow(qPrintable(QStringLiteral("edges-%1").arg(mask))) << mask;
        }
    }

    void previewShadowTileContinuity()
    {
        QFETCH(int, mask);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        config->group(QStringLiteral("Windeco")).writeEntry("ShadowSize", 2);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge realBridge;
        auto real = create(realBridge);
        QVERIFY(real);
        realBridge.client->screenEdges = Qt::Edges::fromInt(mask);
        real->create();
        real->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&realBridge));
        QVERIFY(real->init());
        Q_EMIT real->settings()->reconfigured();
        MaterialTest::Bridge previewBridge;
        auto preview = create(previewBridge);
        QVERIFY(preview);
        previewBridge.client->screenEdges = Qt::Edges::fromInt(mask);
        preview->setProperty("visualParent", QVariant::fromValue<QObject *>(this));
        preview->create();
        preview->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&previewBridge));
        QVERIFY(preview->init());
        const auto reference = real->shadow();
        const auto candidate = preview->shadow();
        if (mask == 15) {
            QVERIFY(!reference);
            QVERIFY(!candidate);
            return;
        }
        QVERIFY(reference);
        QVERIFY(candidate);
        QCOMPARE(candidate->padding(), reference->padding());
        QCOMPARE(candidate->innerShadowRect(), reference->innerShadowRect());

        for (qreal scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
            QCOMPARE(renderShadow(candidate, scale, true, candidate->padding()), renderShadow(reference, scale, false, reference->padding()));
        }
    }

    void resizeBorders_data()
    {
        QTest::addColumn<KDecoration3::BorderSize>("mode");
        QTest::addColumn<bool>("sides");
        QTest::addColumn<bool>("bottom");
        using KDecoration3::BorderSize;
        QTest::newRow("none") << BorderSize::None << true << true;
        QTest::newRow("no-sides") << BorderSize::NoSides << true << false;
        QTest::newRow("tiny") << BorderSize::Tiny << false << false;
        QTest::newRow("normal") << BorderSize::Normal << false << false;
        QTest::newRow("large") << BorderSize::Large << false << false;
    }

    void resizeBorders()
    {
        QFETCH(KDecoration3::BorderSize, mode);
        QFETCH(bool, sides);
        QFETCH(bool, bottom);
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        bridge.options->borderMode = mode;
        Q_EMIT decoration->settings()->borderSizeChanged(mode);
        auto *client = bridge.client;
        auto *window = decoration->window();
        for (qreal scale : {1.0, 1.25, 1.3}) {
            client->outputScale = scale;
            Q_EMIT window->nextScaleChanged();
            const qreal extent = KDecoration3::snapToPixelGrid(decoration->settings()->largeSpacing(), scale);
            const qreal side = sides ? extent : 0;
            const qreal lower = bottom ? extent : 0;
            const QMarginsF expected(side, extent, side, lower);
            QCOMPARE(decoration->resizeOnlyBorders(), expected);
            client->screenEdges = Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge;
            Q_EMIT window->adjacentScreenEdgesChanged(client->screenEdges);
            QCOMPARE(decoration->resizeOnlyBorders(), expected);
            client->maximizedHorizontal = true;
            Q_EMIT window->maximizedHorizontallyChanged(true);
            QCOMPARE(decoration->resizeOnlyBorders(), QMarginsF(0, extent, 0, lower));
            client->maximizedVertical = true;
            Q_EMIT window->maximizedVerticallyChanged(true);
            QCOMPARE(decoration->resizeOnlyBorders(), QMarginsF());
            client->maximizedHorizontal = false;
            Q_EMIT window->maximizedHorizontallyChanged(false);
            QCOMPARE(decoration->resizeOnlyBorders(), QMarginsF(side, 0, side, 0));
            client->maximizedVertical = false;
            Q_EMIT window->maximizedVerticallyChanged(false);
            client->setResizeable(false);
            QCOMPARE(decoration->resizeOnlyBorders(), QMarginsF());
            client->setResizeable(true);
            QCOMPARE(decoration->resizeOnlyBorders(), expected);
            // KWin also uses maximizeableChanged when fixed-size constraints change.
            client->resizeable = false;
            Q_EMIT window->maximizeableChanged(false);
            QCOMPARE(decoration->resizeOnlyBorders(), QMarginsF());
            client->resizeable = true;
            Q_EMIT window->maximizeableChanged(true);
            QCOMPARE(decoration->resizeOnlyBorders(), expected);
        }
    }

    void buttonRepaints_data()
    {
        QTest::addColumn<qreal>("scale");
        QTest::addColumn<bool>("rtl");
        QTest::addColumn<bool>("gtk");
        for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
            for (bool rtl : {false, true}) {
                for (bool gtk : {false, true}) {
                    const auto name = QStringLiteral("%1-%2-%3")
                        .arg(scale).arg(rtl ? "rtl" : "ltr").arg(gtk ? "gtk" : "native");
                    QTest::newRow(qPrintable(name)) << scale << rtl << gtk;
                }
            }
        }
    }

    void buttonRepaints()
    {
        QFETCH(qreal, scale);
        QFETCH(bool, rtl);
        QFETCH(bool, gtk);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        config->group(QStringLiteral("Windeco")).writeEntry("AnimationsEnabled", false);
        QVERIFY(MaterialTest::syncConfig(config));

        const auto oldName = QCoreApplication::applicationName();
        const auto oldDirection = QApplication::layoutDirection();
        const auto restoreApplication = qScopeGuard([&] {
            QCoreApplication::setApplicationName(oldName);
            QApplication::setLayoutDirection(oldDirection);
        });
        QCoreApplication::setApplicationName(gtk ? QStringLiteral("kded6") : oldName);
        QApplication::setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->outputScale = scale;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        bridge.options->borderMode = KDecoration3::BorderSize::None;
        bridge.options->rightButtons = {KDecoration3::DecorationButtonType::Minimize,
            KDecoration3::DecorationButtonType::Maximize, KDecoration3::DecorationButtonType::Close};
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());
        QCoreApplication::processEvents();
        decoration->apply(decoration->nextState()->clone());
        QCoreApplication::processEvents();

        const auto buttons = decoration->findChildren<KDecoration3::DecorationButton *>();
        QCOMPARE(buttons.size(), 3);
        QImage untouched(qCeil(decoration->rect().width() * scale),
                         qCeil(decoration->rect().height() * scale), QImage::Format_ARGB32_Premultiplied);
        untouched.setDevicePixelRatio(scale);
        untouched.fill(QColor(25, 51, 77));
        const QRectF fullRegion = decoration->rect();
        const QRectF outside(-10000, -10000, 1, 1);
        for (auto *button : buttons) {
            const auto geometry = button->geometry();
            QHoverEvent hover(QEvent::HoverEnter, geometry.center(), geometry.center(), QPointF(-1, -1));
            QCoreApplication::sendEvent(button, &hover);
            QVERIFY(button->isHovered());
            const auto render = [&](const QRectF &region, bool clip = false) {
                QImage image = untouched;
                QPainter painter(&image);
                if (clip) painter.setClipRect(region);
                button->paint(&painter, region);
                return image;
            };
            const auto full = render(fullRegion);
            QVERIFY(full != untouched);
            QCOMPARE(render(QRectF()), full);
            QCOMPARE(render(outside), gtk ? full : untouched);
            QVERIFY(button->setProperty("opacity", 0.0));
            QCOMPARE(render(fullRegion), untouched);
            QVERIFY(button->setProperty("opacity", 1.0));

            // Partial damage, including fractional strips at both button edges.
            for (const QRectF &damage : {geometry.adjusted(1, 1, -1, -1),
                     QRectF(geometry.left() - 0.75 / scale, geometry.top(), 1.0 / scale, geometry.height()),
                     QRectF(geometry.right() - 0.25 / scale, geometry.top(), 1.0 / scale, geometry.height())}) {
                QImage expected = untouched;
                {
                    QPainter painter(&expected);
                    painter.setClipRect(damage);
                    painter.setCompositionMode(QPainter::CompositionMode_Source);
                    painter.drawImage(QPointF(0, 0), full);
                }
                QCOMPARE(render(damage, true), expected);
            }
        }
    }

    void queuedButtonLayout()
    {
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        bridge.options->rightButtons = {KDecoration3::DecorationButtonType::Minimize,
            KDecoration3::DecorationButtonType::Maximize, KDecoration3::DecorationButtonType::Close};
        QVERIFY(decoration->init());
        decoration->apply(decoration->nextState()->clone());
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();

        const auto buttons = decoration->findChildren<KDecoration3::DecorationButton *>();
        QCOMPARE(buttons.size(), 3);
        QSignalSpy damage(decoration.get(), &KDecoration3::Decoration::damaged);
        const auto notifyGeometry = [&] {
            for (int i = 0; i < 20; ++i) {
                auto *button = buttons.at(i % buttons.size());
                Q_EMIT button->geometryChanged(button->geometry());
            }
            damage.clear(); // Ignore each button's immediate damage notification.
        };
        notifyGeometry();
        QCoreApplication::processEvents();
        QCOMPARE(damage.count(), 1);
        QCoreApplication::processEvents();
        QCOMPARE(damage.count(), 1);

        notifyGeometry();
        // A synchronous layout must consume the pending request as well.
        Q_EMIT decoration->window()->widthChanged(decoration->window()->width());
        QCOMPARE(damage.count(), 1);
        QCoreApplication::processEvents();
        QCOMPARE(damage.count(), 1);

        const auto resizeWindow = [&](qreal width) {
            bridge.client->windowSize.setWidth(width);
            Q_EMIT decoration->window()->sizeChanged(bridge.client->windowSize);
            Q_EMIT decoration->window()->widthChanged(width);
        };
        const auto previousGeometry = buttons.first()->geometry();
        resizeWindow(800);
        QVERIFY(buttons.first()->geometry() != previousGeometry);
        const auto damageAfterResize = damage.count();
        QCoreApplication::processEvents();
        QCOMPARE(damage.count(), damageAfterResize);

        // A size change arriving during layout must still request a follow-up.
        auto *target = buttons.last();
        const QSizeF originalSize = target->size();
        bool changedSize = false;
        const auto connection = connect(buttons.first(), &KDecoration3::DecorationButton::geometryChanged,
            decoration.get(), [&](const QRectF &) {
                if (!changedSize) {
                    changedSize = true;
                    auto geometry = target->geometry();
                    geometry.setWidth(geometry.width() + 5);
                    target->setGeometry(geometry);
                }
            });
        resizeWindow(900);
        QVERIFY(changedSize);
        QTRY_COMPARE(target->size(), originalSize);
        disconnect(connection);
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();

        notifyGeometry();
        decoration.reset();
        QCoreApplication::processEvents(); // Destruction cancels queued layout work.
    }

    void hamburgerIcon()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("HamburgerMenu", true);
        group.writeEntry("MenuAlwaysShow", true);
        group.writeEntry("SearchEnabled", false);
        group.writeEntry("AnimationsEnabled", false);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->applicationMenuAvailable = true;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());

        QObject *model = nullptr;
        for (auto *object : decoration->findChildren<QObject *>()) {
            if (qstrcmp(object->metaObject()->className(), "Material::AppMenuModel") == 0) model = object;
        }
        QVERIFY(model);
        QMenu menu;
        for (const auto &title : {"File", "Edit", "View", "Tools", "Settings", "Help"}) {
            menu.addMenu(QString::fromLatin1(title))->addAction(QStringLiteral("Action"));
        }
        // Supply a menu to the real model without requiring an external D-Bus exporter.
        QVERIFY(QMetaObject::invokeMethod(model, "onMenuUpdated", Qt::DirectConnection, Q_ARG(QMenu *, &menu)));
        const auto findOverflow = [&]() -> KDecoration3::DecorationButton * {
            for (auto *button : decoration->findChildren<KDecoration3::DecorationButton *>()) {
                if (qstrcmp(button->metaObject()->className(), "Material::MenuOverflowButton") == 0) return button;
            }
            return nullptr;
        };
        QTRY_VERIFY(findOverflow());
        auto *overflow = findOverflow();
        QTRY_VERIFY(overflow->isVisible());
        QVERIFY(overflow->setProperty("opacity", 1.0));
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();

        QImage image(qCeil(decoration->rect().width()), qCeil(decoration->rect().height()),
                     QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        {
            QPainter painter(&image);
            painter.setPen(Qt::NoPen);
            overflow->paint(&painter, decoration->rect());
            QCOMPARE(painter.pen().style(), Qt::NoPen);
        }
        // An idle hamburger has no background: its three strokes must be visible.
        int paintedRows = 0;
        for (int y = 0; y < image.height(); ++y) {
            bool painted = false;
            for (int x = 0; x < image.width(); ++x) painted |= qAlpha(image.pixel(x, y)) > 0;
            paintedRows += painted;
        }
        QVERIFY(paintedRows >= 3);

        // The overflow button must still react to real menu-layout changes.
        group.writeEntry("HamburgerMenu", false);
        QVERIFY(MaterialTest::syncConfig(config));
        Q_EMIT decoration->settings()->reconfigured();
        const auto resizeWindow = [&](qreal width) {
            bridge.client->windowSize.setWidth(width);
            Q_EMIT decoration->window()->sizeChanged(bridge.client->windowSize);
            Q_EMIT decoration->window()->widthChanged(width);
        };
        resizeWindow(150);
        QTRY_VERIFY(overflow->isVisible());
        resizeWindow(900);
        QTRY_VERIFY(!overflow->isVisible());
        resizeWindow(150);
        QTRY_VERIFY(overflow->isVisible());
    }

    void overflowHideCallbacks_data()
    {
        QTest::addColumn<int>("scenario");
        QTest::newRow("replace-popup") << 0;
        QTest::newRow("reset-buttons") << 1;
        QTest::newRow("overflow-disappears") << 2;
    }

    void overflowHideCallbacks()
    {
        QFETCH(int, scenario);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto settings = config->group(QStringLiteral("Windeco"));
        settings.writeEntry("HamburgerMenu", true);
        settings.writeEntry("MenuAlwaysShow", true);
        settings.writeEntry("SearchEnabled", false);
        settings.writeEntry("AnimationsEnabled", false);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        bridge.client->applicationMenuAvailable = true;
        bridge.client->showPopups = true;
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());
        QObject *model = nullptr;
        QObject *buttons = nullptr;
        for (auto *object : decoration->findChildren<QObject *>()) {
            if (qstrcmp(object->metaObject()->className(), "Material::AppMenuModel") == 0) model = object;
            if (qstrcmp(object->metaObject()->className(), "Material::AppMenuButtonGroup") == 0) buttons = object;
        }
        QVERIFY(model);
        QVERIFY(buttons);
        QMenu menu;
        menu.addMenu(QStringLiteral("File"))->addAction(QStringLiteral("Action"));
        // This fixture has neither an importer nor a signal sender.
        QVERIFY(QMetaObject::invokeMethod(model, "onMenuUpdated", Qt::DirectConnection, Q_ARG(QMenu *, &menu)));
        QTRY_VERIFY(buttons->property("overflowing").toBool());
        QVERIFY(QMetaObject::invokeMethod(buttons, "requestActivateOverflow", Qt::DirectConnection));
        const QPointer<QMenu> popup(qobject_cast<QMenu *>(QApplication::activePopupWidget()));
        QVERIFY(popup);
        QVERIFY(popup->isVisible());
        bool hidden = false;
        QPointer<QMenu> reopened;
        connect(popup, &QMenu::aboutToHide, buttons, [&] {
            if (hidden) return;
            hidden = true;
            if (scenario == 2) {
                settings.writeEntry("HamburgerMenu", false);
                QVERIFY(MaterialTest::syncConfig(config));
                Q_EMIT decoration->settings()->reconfigured();
                QVERIFY(!buttons->property("overflowing").toBool());
            } else if (scenario == 0) {
                QMetaObject::invokeMethod(buttons, "requestActivateOverflow", Qt::DirectConnection);
                reopened = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            }
        });
        if (scenario == 1) {
            bridge.client->applicationMenuAvailable = false;
            Q_EMIT decoration->window()->hasApplicationMenuChanged(false);
            QTRY_VERIFY(popup.isNull());
            QCOMPARE(buttons->property("currentIndex").toInt(), -1);
            // CR-01: a trigger after reset must not open a popup for index -1.
            QVERIFY(QMetaObject::invokeMethod(buttons, "requestActivateOverflow", Qt::DirectConnection));
            QVERIFY(!QApplication::activePopupWidget());
        } else {
            QVERIFY(QMetaObject::invokeMethod(buttons, "requestActivateOverflow", Qt::DirectConnection));
            QVERIFY(hidden);
            if (scenario == 2) {
                QVERIFY(!QApplication::activePopupWidget());
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                QVERIFY(popup.isNull());
                return;
            }
            QVERIFY(reopened);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(popup.isNull());
            QVERIFY(reopened);
            QCOMPARE(QApplication::activePopupWidget(), reopened.data());
            QVERIFY(reopened->isVisible());
            reopened->hide();
        }
    }

    void previewButtonBackdrop_data()
    {
        QTest::addColumn<qreal>("scale");
        QTest::addColumn<KDecoration3::BorderSize>("border");
        QTest::addColumn<bool>("mapped");
        QTest::addColumn<bool>("clipped");
        QTest::addColumn<qreal>("opacity");
        QTest::addColumn<QPainter::CompositionMode>("composition");
        for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
            for (auto border : {KDecoration3::BorderSize::None, KDecoration3::BorderSize::Tiny,
                                KDecoration3::BorderSize::Normal}) {
                for (bool mapped : {false, true}) {
                    for (bool clipped : {false, true}) {
                        const auto name = QStringLiteral("%1-%2-%3-%4").arg(scale).arg(int(border)).arg(mapped).arg(clipped);
                        QTest::newRow(qPrintable(name + QStringLiteral("-opaque")))
                            << scale << border << mapped << clipped << 1.0 << QPainter::CompositionMode_SourceOver;
                        QTest::newRow(qPrintable(name + QStringLiteral("-faded-source")))
                            << scale << border << mapped << clipped << 0.6 << QPainter::CompositionMode_Source;
                    }
                }
            }
        }
    }

    void previewButtonBackdrop()
    {
        QFETCH(qreal, scale);
        QFETCH(KDecoration3::BorderSize, border);
        QFETCH(bool, mapped);
        QFETCH(bool, clipped);
        QFETCH(qreal, opacity);
        QFETCH(QPainter::CompositionMode, composition);
        auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
        auto group = config->group(QStringLiteral("Windeco"));
        group.writeEntry("CornerRadius", 16);
        group.writeEntry("AnimationsEnabled", false);
        QVERIFY(MaterialTest::syncConfig(config));
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        decoration->setProperty("visualParent", QVariant::fromValue<QObject *>(this));
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        bridge.options->borderMode = border;
        bridge.options->rightButtons = {KDecoration3::DecorationButtonType::Close};
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        decoration->apply(decoration->nextState()->clone());
        QCoreApplication::processEvents();
        decoration->apply(decoration->nextState()->clone());
        const auto buttons = decoration->findChildren<KDecoration3::DecorationButton *>();
        QCOMPARE(buttons.size(), 1);
        auto *button = buttons.first();
        const auto center = button->geometry().center();
        QHoverEvent hover(QEvent::HoverEnter, center, center, QPointF(-1, -1));
        QCoreApplication::sendEvent(button, &hover);
        QVERIFY(button->isHovered());

        const QSize size = ((decoration->rect().size() + QSizeF(12, 12)) * scale).toSize();
        QImage surface(size, QImage::Format_ARGB32_Premultiplied);
        surface.setDevicePixelRatio(scale);
        surface.fill(Qt::transparent);
        const auto setupPainter = [&](QPainter &painter, bool applyClip) {
            painter.setRenderHint(QPainter::Antialiasing);
            if (mapped) {
                painter.setWindow(0, 0, 800, 600);
                painter.setViewport(7, 9, 600, 450);
            }
            painter.translate(3.25, 4.5);
            if (applyClip) {
                QPainterPath clip;
                clip.addEllipse(QRectF(5.3, 4.7, decoration->rect().width() - 12.1, 90.6));
                painter.setClipPath(clip);
            }
        };
        const auto paint = [&](QImage &image, qreal callerOpacity, QPainter::CompositionMode callerComposition, bool applyClip) {
            QPainter painter(&image);
            setupPainter(painter, applyClip);
            painter.setOpacity(callerOpacity);
            painter.setCompositionMode(callerComposition);
            const auto transform = painter.deviceTransform();
            decoration->paint(&painter, decoration->rect());
            QCOMPARE(painter.deviceTransform(), transform);
            QCOMPARE(painter.opacity(), callerOpacity);
            QCOMPARE(painter.compositionMode(), callerComposition);
        };
        paint(surface, 1.0, QPainter::CompositionMode_SourceOver, false);
        QImage expected = surface;
        expected.fill(QColor(40, 70, 90));
        QImage actual = expected;
        {
            QPainter painter(&expected);
            setupPainter(painter, clipped);
            painter.resetTransform();
            painter.setOpacity(opacity);
            painter.drawImage(QPointF(0, 0), surface);
        }
        // KWin's preview already contains the shadow. Painting the hovered
        // decoration must compose over it just as a separate surface would,
        // with any antialiased clip applied only when compositing that surface.
        paint(actual, opacity, composition, clipped);
        QCOMPARE(actual, expected);
    }

    void opaqueState()
    {
        MaterialTest::Bridge bridge;
        auto decoration = create(bridge);
        QVERIFY(decoration);
        decoration->create();
        decoration->setSettings(std::make_shared<KDecoration3::DecorationSettings>(&bridge));
        QVERIFY(decoration->init());
        Q_EMIT decoration->settings()->reconfigured();
        const auto apply = [&] { decoration->apply(decoration->nextState()->clone()); };
        auto *client = bridge.client;
        auto *window = decoration->window();
        const auto setting = [&](const char *key, const QVariant &value) {
            auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
            config->group(QStringLiteral("Windeco")).writeEntry(key, value);
            QVERIFY(MaterialTest::syncConfig(config));
            Q_EMIT decoration->settings()->reconfigured();
        };
        apply();
        QVERIFY(!decoration->isOpaque());
        client->maximizedHorizontal = client->maximizedVertical = true;
        Q_EMIT window->maximizedChanged(true);
        QVERIFY(!decoration->isOpaque());
        apply();
        QVERIFY(decoration->isOpaque());
        for (qreal scale : {1.0, 1.25, 1.5, 2.0}) {
            client->outputScale = scale;
            Q_EMIT window->nextScaleChanged();
            apply();
            QVERIFY(decoration->isOpaque());
            QImage image(qRound(decoration->rect().width() * scale),
                         qRound(decoration->borders().top() * scale), QImage::Format_ARGB32_Premultiplied);
            QVERIFY(!image.isNull());
            image.setDevicePixelRatio(scale);
            image.fill(Qt::transparent);
            {
                QPainter painter(&image);
                decoration->paint(&painter, QRectF(0, 0, image.width() / scale, image.height() / scale));
            }
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    QCOMPARE(qAlpha(image.pixel(x, y)), 255);
                }
            }
        }
        setting("ActiveOpacity", 0.6);
        QVERIFY(!decoration->isOpaque());
        setting("ActiveOpacity", 1.0);
        QVERIFY(decoration->isOpaque());
        setting("InactiveOpacity", 0.5);
        client->active = false;
        Q_EMIT window->activeChanged(false);
        QVERIFY(!decoration->isOpaque());
        client->active = true;
        Q_EMIT window->activeChanged(true);
        QVERIFY(decoration->isOpaque());
        setting("HideTitleBar", true);
        apply();
        QVERIFY(!decoration->isOpaque());
        setting("HideTitleBar", false);
        apply();
        QVERIFY(decoration->isOpaque());
        client->shaded = true;
        Q_EMIT window->shadedChanged(true);
        QVERIFY(!decoration->isOpaque());
        client->shaded = false;
        Q_EMIT window->shadedChanged(false);
        apply();
        QVERIFY(decoration->isOpaque());
        client->maximizedHorizontal = client->maximizedVertical = false;
        Q_EMIT window->maximizedChanged(false);
        QVERIFY(!decoration->isOpaque());
        apply();
        QVERIFY(!decoration->isOpaque());
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir config;
    if (!config.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QApplication app(argc, argv);
    DecorationStateTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "DecorationStateTest.moc"
