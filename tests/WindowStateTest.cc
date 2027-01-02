// SPDX-License-Identifier: GPL-2.0-or-later
#include "WindowState.h"
#include "KConfigSync.h"
#include "WindowStateScope.h"
#include "TilingController.h"
#include "InternalSettings.h"
#include "ExceptionList.h"
#include "SettingsProvider.h"
#include "DecorationTestBackend.h"
#include <KDecoration3/Decoration>
#include <KConfigGroup>
#include <KSharedConfig>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDBusConnection>
#include <QRectF>
#include <QScopedValueRollback>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

// Match the runtime base-class name without including any private KWin header.
namespace KWin {
class Tile : public QObject {
    Q_OBJECT
    Q_PROPERTY(QRectF relativeGeometry MEMBER m_region NOTIFY relativeGeometryChanged)
    QRectF m_region;
public:
    using QObject::QObject;
Q_SIGNALS:
    void relativeGeometryChanged();
};
class QuickRootTile : public QObject {
    Q_OBJECT
public:
    void bind(QObject *tile, int edges = 2) {
        const QList<int> modes{2, 4, 1, 8, 3, 5, 10, 12};
        QVariantList tiles;
        for (int mode : modes) tiles.append(QVariant::fromValue(mode == edges ? tile : new QObject(this)));
        setProperty("tiles", tiles);
        tile->setProperty("parent", QVariant::fromValue<QObject *>(this));
    }
};
class WaylandWindow : public QObject {
    Q_OBJECT
    Q_PROPERTY(QList<QObject *> desktops MEMBER m_desktops)
    QList<QObject *> m_desktops;
public:
    void close() { Q_EMIT closed(); }
    void map() { Q_EMIT readyForPaintingChanged(); }
    void changedTile() { Q_EMIT tileChanged(reinterpret_cast<KWin::Tile *>(property("tile").value<QObject *>())); }
    void startInteraction() { Q_EMIT interactiveMoveResizeStarted(); }
    void finishInteraction() { Q_EMIT interactiveMoveResizeFinished(); }
    void stepInteraction() { Q_EMIT interactiveMoveResizeStepped(property("frameGeometry").toRectF()); }
signals:
    void closed();
    void readyForPaintingChanged();
    void tileChanged(KWin::Tile *tile);
    void requestedTileChanged();
    void frameGeometryAboutToChange();
    void frameGeometryChanged();
    void maximizedAboutToChange(int mode);
    void maximizedChanged();
    void fullScreenChanged();
    void interactiveMoveResizeStepped(const QRectF &geometry);
    void interactiveMoveResizeStarted();
    void interactiveMoveResizeFinished();
};
}

class NativeDesktop : public QObject { Q_OBJECT public: using QObject::QObject; };
class DesktopWindow : public KWin::WaylandWindow {
    Q_OBJECT
    Q_PROPERTY(QList<NativeDesktop *> desktops READ desktops WRITE setDesktops)
    QList<NativeDesktop *> m_desktops;
public:
    QList<NativeDesktop *> desktops() const { return m_desktops; }
    void setDesktops(const QList<NativeDesktop *> &desktops) { m_desktops = desktops; }
};

class NativeRectangle {
    Q_GADGET
    Q_PROPERTY(double x MEMBER x)
    Q_PROPERTY(double y MEMBER y)
    Q_PROPERTY(double width MEMBER width)
    Q_PROPERTY(double height MEMBER height)
public:
    double x = 0, y = 0, width = 0, height = 0;
};
Q_DECLARE_METATYPE(NativeRectangle)

class ScopeWorkspace : public QObject {
    Q_OBJECT
public:
    void removeOutput(QObject *output) { Q_EMIT outputRemoved(output); }
    void addOutput(QObject *output) { Q_EMIT outputAdded(output); }
    void finish() { Q_EMIT outputsChanged(); }
    int topologyListeners() const { return receivers(SIGNAL(outputsChanged())); }
signals:
    void screenOrderChanged();
    void outputRemoved(QObject *output);
    void outputAdded(QObject *output);
    void outputsChanged();
    void desktopsChanged();
    void desktopLayoutChanged();
};

class StateDecoration : public KDecoration3::Decoration {
public:
    StateDecoration(QObject *owner, MaterialTest::Bridge *bridge)
        : Decoration(owner, {QVariantMap{{QStringLiteral("bridge"), QVariant::fromValue<KDecoration3::DecorationBridge *>(bridge)}}}) {}
    bool init() override { return true; }
    void paint(QPainter *, const QRectF &) override {}
};

static QList<QVariantMap> immediateRequests;
static int immediateCalls = 0;
static bool immediateAvailable = true;
static bool immediateSucceeds = true;
static std::function<void()> immediateHook;
static QList<QVariantMap> prepareRequests;
static bool prepareAvailable = false;
static bool prepareSucceeds = true;
static int prepareCalls = 0;
static bool prepareMinimizes = false;
static QVariant preparedDesktops;
static QObject *testWorkspace = nullptr;
static int workspaceLookups = 0;
static bool savedWindowMatches = false;
static bool savedWindowMatchAvailable = true;
static QList<QVariantMap> matchRequests;
namespace Material {
WindowRestoreResult matchesSavedWindowState(KDecoration3::Decoration *, const QVariantMap &state) {
    matchRequests.append(state);
    if (!savedWindowMatchAvailable) return WindowRestoreResult::Unavailable;
    return savedWindowMatches ? WindowRestoreResult::Succeeded : WindowRestoreResult::Failed;
}
QObject *windowStateWorkspace() { ++workspaceLookups; return testWorkspace; }
WindowRestoreResult prepareWindowStateImmediately(KDecoration3::Decoration *decoration, const QVariantMap &state)
{
    ++prepareCalls;
    if (!prepareAvailable) return WindowRestoreResult::Unavailable;
    prepareRequests.append(state);
    if (!prepareSucceeds) return WindowRestoreResult::Failed;
    if (prepareMinimizes) decoration->parent()->setProperty("minimized", true);
    if (preparedDesktops.isValid()) decoration->parent()->setProperty("desktops", preparedDesktops);
    return WindowRestoreResult::Succeeded;
}
WindowRestoreResult restoreWindowStateImmediately(KDecoration3::Decoration *, const QVariantMap &state)
{
    ++immediateCalls;
    if (!immediateAvailable) return WindowRestoreResult::Unavailable;
    immediateRequests.append(state);
    if (immediateHook) immediateHook();
    return immediateSucceeds ? WindowRestoreResult::Succeeded : WindowRestoreResult::Failed;
}

}

class WindowStateTest : public QObject {
    Q_OBJECT
    ScopeWorkspace defaultWorkspace;
    QObject defaultOutput;
    QString currentScope() const {
        const auto scope = Material::WindowStateScope::self()->current();
        return scope.isEmpty() ? Material::windowConfigurationScope(testWorkspace) : scope;
    }
    void setup(KWin::WaylandWindow &window, const QString &app) {
        window.setProperty("desktopFileName", app);
        window.setProperty("output", QVariant::fromValue(&defaultOutput));
        window.setProperty("normalWindow", true);
        window.setProperty("maximizeMode", 0);
        window.setProperty("frameGeometry", QVariant::fromValue(NativeRectangle{40, 60, 800, 500}));
    }
private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
    }
    void init() {
        defaultOutput.setProperty("name", "Virtual-0");
        defaultOutput.setProperty("geometry", QRect(0, 0, 1280, 800));
        defaultWorkspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&defaultOutput}));
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{}));
        testWorkspace = &defaultWorkspace;
    }
    void conflictingScriptDisablesRestorationWithoutChangingPreference() {
        auto kwin = KSharedConfig::openConfig("kwinrc");
        auto material = KSharedConfig::openConfig("kdecoration_materialrc");
        auto plugins = kwin->group("Plugins");
        auto windeco = material->group("Windeco");
        const auto originalScript = plugins.readEntry("rememberwindowpositionsEnabled", QVariant());
        const auto originalPreference = windeco.readEntry("RememberWindowState", QVariant());
        const auto restore = qScopeGuard([&] {
            if (originalScript.isValid()) plugins.writeEntry("rememberwindowpositionsEnabled", originalScript);
            else plugins.deleteEntry("rememberwindowpositionsEnabled");
            if (originalPreference.isValid()) windeco.writeEntry("RememberWindowState", originalPreference);
            else windeco.deleteEntry("RememberWindowState");
            MaterialTest::syncConfig(kwin);
            MaterialTest::syncConfig(material);
        });
        for (bool preference : {false, true}) {
            plugins.writeEntry("rememberwindowpositionsEnabled", false);
            MaterialTest::syncConfig(kwin);
            windeco.writeEntry("RememberWindowState", preference);
            MaterialTest::syncConfig(material);
            Material::SettingsProvider provider;
            QCOMPARE(provider.internalSettings("ConflictTest")->rememberWindowState(), preference);
            for (bool enabled : {true, false, true, false}) {
                if (enabled) plugins.writeEntry("rememberwindowpositionsEnabled", true);
                else plugins.deleteEntry("rememberwindowpositionsEnabled");
                MaterialTest::syncConfig(kwin); // Same atomic KConfig save used by the KWin Scripts KCM.
                QTRY_COMPARE(provider.rememberWindowPositionsEnabled(), enabled);
                const auto settings = provider.internalSettings("ConflictTest");
                QCOMPARE(settings->rememberWindowState(), preference && !enabled);
                auto exception = Material::InternalSettingsPtr::create();
                exception->setMask(Material::ExceptionMask::ExcludeWindowPosition | Material::ExceptionMask::RestoreWindowTiling);
                exception->setExcludeWindowPosition(false);
                exception->setRestoreWindowTiling(true);
                QCOMPARE(provider.createMergedSettings(settings, exception)->rememberWindowState(), preference && !enabled);
                material->reparseConfiguration();
                QCOMPARE(windeco.readEntry("RememberWindowState", !preference), preference);
            }
        }
    }
    void defaultsAndSettingsCopy() {
        Material::InternalSettings settings;
        settings.setDefaults();
        QVERIFY(settings.rememberWindowState());
        QVERIFY(settings.rememberWindowScreen());
        QVERIFY(!settings.rememberWindowDesktop());
        QVERIFY(!settings.resizeOtherTiledWindows());
        QVERIFY(!settings.restoreWindowTiling());
        QVERIFY(settings.useKWinPlacementForAdditionalWindows());
        auto source = Material::InternalSettingsPtr::create();
        auto copy = Material::InternalSettingsPtr::create();
        source->setRememberWindowState(false);
        source->setRememberWindowScreen(false);
        source->setRememberWindowDesktop(true);
        source->setResizeOtherTiledWindows(true);
        source->setUseKWinPlacementForAdditionalWindows(false);
        Material::copyInternalSettings(source, copy);
        QVERIFY(!copy->rememberWindowState());
        QVERIFY(!copy->rememberWindowScreen());
        QVERIFY(copy->rememberWindowDesktop());
        QVERIFY(copy->resizeOtherTiledWindows());
        QVERIFY(!copy->useKWinPlacementForAdditionalWindows());
    }
    void additionalWindowPlacement_data() {
        QTest::addColumn<bool>("enabled");
        QTest::addColumn<QString>("otherKind");
        QTest::addColumn<bool>("skip");
        QTest::newRow("policy-disabled") << false << QString("same") << false;
        QTest::newRow("first-window") << true << QString("none") << false;
        QTest::newRow("same-application") << true << QString("same") << true;
        QTest::newRow("same-tag") << true << QString("same-tag") << true;
        QTest::newRow("different-tags") << true << QString("different-tags") << false;
        QTest::newRow("only-sibling-tagged") << true << QString("sibling-tag") << false;
        QTest::newRow("only-new-window-tagged") << true << QString("new-tag") << false;
        QTest::newRow("minimized-sibling") << true << QString("minimized") << true;
        QTest::newRow("resource-class-fallback") << true << QString("fallback") << true;
        QTest::newRow("other-application") << true << QString("different") << false;
        QTest::newRow("closing-sibling") << true << QString("deleted") << false;
        QTest::newRow("dialog") << true << QString("dialog") << false;
        QTest::newRow("transient") << true << QString("transient") << false;
    }
    void additionalWindowPlacement() {
        QFETCH(bool, enabled);
        QFETCH(QString, otherKind);
        QFETCH(bool, skip);
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        QScopedValueRollback restoreSuccess(immediateSucceeds, true);
        QObject currentDesktop, savedDesktop;
        currentDesktop.setProperty("id", "current");
        savedDesktop.setProperty("id", "saved");
        const auto originalDesktops = QVariant::fromValue(QList<QObject *>{&currentDesktop});
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        const QString app = "org.example.StateTest.Additional." + QUuid::createUuid().toString();
        KWin::WaylandWindow window, other;
        setup(window, app);
        setup(other, otherKind == "different" ? app + ".Other" : app);
        window.setProperty("desktops", originalDesktops);
        other.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        if (otherKind == "same-tag" || otherKind == "different-tags" || otherKind == "new-tag")
            window.setProperty("tag", "main");
        if (otherKind == "same-tag") other.setProperty("tag", "main");
        if (otherKind == "different-tags" || otherKind == "sibling-tag") other.setProperty("tag", "preferences");
        if (otherKind == "minimized") other.setProperty("minimized", true);
        if (otherKind == "deleted") other.setProperty("deleted", true);
        if (otherKind == "dialog") other.setProperty("normalWindow", false);
        if (otherKind == "transient") other.setProperty("transient", true);
        if (otherKind == "fallback") {
            for (auto *item : {&window, &other}) {
                item->setProperty("desktopFileName", QVariant());
                item->setProperty("resourceClass", app);
            }
        }
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(otherKind == "none" ?
            QList<QObject *>{} : QList<QObject *>{&other}));
        auto saved = Material::captureWindowState(&window);
        saved.insert("position", QVariantMap{{"x", 200}, {"y", 250}});
        const auto scope = currentScope();
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, saved, scope));
        const auto preparations = prepareRequests.size();
        const auto restores = immediateRequests.size();
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, enabled);
        QCOMPARE(prepareRequests.size() - preparations, skip ? 0 : 1);
        if (skip) {
            QCOMPARE(window.property("desktops"), originalDesktops);
            QVERIFY(!window.property("minimized").toBool());
        }
        window.map();
        QCOMPARE(immediateRequests.size() - restores, skip ? 0 : 1);
        if (!skip) QCOMPARE(immediateRequests.last().value("position"), saved.value("position"));
        QVERIFY(!window.property("minimized").toBool());
        if (skip) {
            QCOMPARE(window.property("desktops"), originalDesktops);
            window.close();
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap(),
                     Material::captureWindowState(&window).value("position").toMap());
        }
    }
    void additionalWindowPolicyIsRecheckedAtFirstFrame_data() {
        QTest::addColumn<QString>("change");
        QTest::addColumn<bool>("userMoved");
        QTest::addColumn<bool>("restores");
        QTest::newRow("still-additional") << QString("none") << false << false;
        QTest::newRow("late-tag") << QString("tag") << false << true;
        QTest::newRow("identity-changed") << QString("identity") << false << true;
        QTest::newRow("policy-disabled") << QString("policy") << false << true;
        QTest::newRow("sibling-closed") << QString("closed") << false << true;
        QTest::newRow("user-moved-identity-changed") << QString("identity") << true << false;
        QTest::newRow("user-moved-policy-disabled") << QString("policy") << true << false;
    }
    void additionalWindowPolicyIsRecheckedAtFirstFrame() {
        QFETCH(QString, change);
        QFETCH(bool, userMoved);
        QFETCH(bool, restores);
        QScopedValueRollback availability(immediateAvailable, true);
        QScopedValueRollback success(immediateSucceeds, true);
        const QString app = "org.example.StateTest.Recheck." + QUuid::createUuid().toString();
        KWin::WaylandWindow window, other;
        setup(window, app);
        setup(other, app);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&other}));
        auto saved = Material::captureWindowState(&window);
        saved.insert("position", QVariantMap{{"x", 200}, {"y", 250}});
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), saved, currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        if (userMoved) window.startInteraction();
        if (change == "identity" || change == "tag") {
            if (change == "tag") window.setProperty("tag", "preferences");
            else window.setProperty("desktopFileName", QString(app + ".Final"));
            QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), saved, currentScope()));
        }
        if (change == "policy") Material::configureWindowState(&decoration, true, true, true, false, false);
        if (change == "closed") other.setProperty("deleted", true);
        const auto count = immediateRequests.size();
        window.map();
        QCOMPARE(immediateRequests.size() - count, restores ? 1 : 0);
        if (restores) QCOMPARE(immediateRequests.last().value("position"), saved.value("position"));
    }
    void closeBeforeRefreshProtectsLateTag_data() {
        QTest::addColumn<bool>("additional");
        QTest::newRow("before-first-frame") << false;
        QTest::newRow("after-kwin-placement") << true;
    }
    void closeBeforeRefreshProtectsLateTag() {
        QFETCH(bool, additional);
        KWin::WaylandWindow window, other;
        const QString app = "org.example.StateTest.Close." + QUuid::createUuid().toString();
        setup(window, app);
        setup(other, app);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(additional ?
            QList<QObject *>{&other} : QList<QObject *>{}));
        const auto scope = currentScope();
        window.setProperty("tag", "preferences");
        const auto key = Material::windowStateKey(&window);
        auto state = Material::captureWindowState(&window);
        state.insert("position", QVariantMap{{"x", 400}, {"y", 300}});
        QVERIFY(Material::writeWindowState(key, state, scope));
        const auto saved = Material::readWindowState(key, scope);
        window.setProperty("tag", "");
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        if (additional) window.map();
        window.setProperty("tag", "preferences");
        window.close();
        QCOMPARE(Material::readWindowState(key, scope), saved);
    }
    void lateTagWithoutSavedStateAllowsSavingOnClose() {
        const QString app = "org.example.StateTest.LateTag." + QUuid::createUuid().toString();
        KWin::WaylandWindow window, other;
        setup(window, app);
        setup(other, app);
        other.setProperty("tag", "main");
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&other}));
        const auto scope = currentScope();
        const auto untagged = Material::windowStateKey(&window);
        auto saved = Material::captureWindowState(&window);
        saved.insert("position", QVariantMap{{"x", 200}, {"y", 250}});
        QVERIFY(Material::writeWindowState(untagged, saved, scope));

        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        window.setProperty("tag", "preferences");
        const auto tagged = Material::windowStateKey(&window);
        window.map();
        const auto position = Material::captureWindowState(&window).value("position").toMap();
        window.close();
        QCOMPARE(Material::readCurrentWindowState(tagged, scope, true).value("position").toMap(), position);
        QCOMPARE(Material::readCurrentWindowState(untagged, scope, true).value("position").toMap(), saved.value("position").toMap());
    }
    void additionalWindowWaitsForWorkspace_data() {
        QTest::addColumn<bool>("sibling");
        QTest::addColumn<bool>("beforeMap");
        QTest::newRow("preparation-first") << false << true;
        QTest::newRow("preparation-additional") << true << true;
        QTest::newRow("first-frame-first") << false << false;
        QTest::newRow("first-frame-additional") << true << false;
    }
    void additionalWindowWaitsForWorkspace() {
        QFETCH(bool, sibling);
        QFETCH(bool, beforeMap);
        QScopedValueRollback preparation(prepareAvailable, true);
        QScopedValueRollback availability(immediateAvailable, true);
        QScopedValueRollback success(immediateSucceeds, true);
        const QString app = "org.example.StateTest.Workspace." + QUuid::createUuid().toString();
        KWin::WaylandWindow window, other;
        setup(window, app);
        setup(other, app);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(sibling ? QList<QObject *>{&other} : QList<QObject *>{}));
        auto saved = Material::captureWindowState(&window);
        saved.insert("position", QVariantMap{{"x", 200}, {"y", 250}});
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), saved, currentScope()));
        QScopedValueRollback workspace(testWorkspace, static_cast<QObject *>(nullptr));
        const auto preparations = prepareCalls;
        const auto restores = immediateRequests.size();
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        QCOMPARE(prepareCalls, preparations);
        if (!beforeMap) window.map();
        QCOMPARE(immediateRequests.size(), restores);
        const auto lookups = workspaceLookups;
        testWorkspace = &defaultWorkspace;
        QTRY_VERIFY_WITH_TIMEOUT(workspaceLookups > lookups, 1500);
        if (beforeMap) {
            QCOMPARE(prepareCalls - preparations, sibling ? 0 : 1);
            window.map();
        }
        QCOMPARE(immediateRequests.size() - restores, sibling ? 0 : 1);
        if (!sibling) QCOMPARE(immediateRequests.last().value("position"), saved.value("position"));
    }
    void missingWorkspaceNeverAppliesSavedPlacement() {
        QScopedValueRollback preparation(prepareAvailable, true);
        QScopedValueRollback availability(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.NoWorkspace." + QUuid::createUuid().toString());
        const auto scope = currentScope();
        const auto key = Material::windowStateKey(&window);
        auto saved = Material::captureWindowState(&window);
        saved.insert("position", QVariantMap{{"x", 200}, {"y", 250}});
        QVERIFY(Material::writeWindowState(key, saved, scope));
        const auto persisted = Material::readWindowState(key, scope);
        QScopedValueRollback workspace(testWorkspace, static_cast<QObject *>(nullptr));
        const auto preparations = prepareCalls;
        const auto restores = immediateRequests.size();
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        window.map();
        const auto lookups = workspaceLookups;
        QTRY_VERIFY_WITH_TIMEOUT(workspaceLookups > lookups, 1500);
        QCOMPARE(prepareCalls, preparations);
        QCOMPARE(immediateRequests.size(), restores);
        window.close();
        QCOMPARE(Material::readWindowState(key, scope), persisted);
    }
    void siblingAppearsAfterPreparation() {
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QObject currentDesktop, savedDesktop;
        const auto original = QVariant::fromValue(QList<QObject *>{&currentDesktop});
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        KWin::WaylandWindow window, other;
        const QString app = "org.example.StateTest.LateSibling." + QUuid::createUuid().toString();
        setup(window, app);
        setup(other, app);
        window.setProperty("desktops", original);
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true, false, true);
        QVERIFY(window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), preparedDesktops);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&other}));
        const auto restores = immediateRequests.size();
        window.map();
        QCOMPARE(immediateRequests.size(), restores);
        QCOMPARE(window.property("desktops"), original);
        QVERIFY(!window.property("minimized").toBool());
    }
    void disabledDoesNotCreateOrDiscoverAnything() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Disabled." + QUuid::createUuid().toString());
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto children = window.children().size();
        const auto lookups = workspaceLookups;
        const auto preparations = prepareCalls;
        const auto restores = immediateRequests.size();
        Material::configureWindowState(&decoration, false);
        window.map();
        window.startInteraction();
        window.stepInteraction();
        window.finishInteraction();
        window.changedTile();
        window.close();
        QCoreApplication::processEvents();
        QCOMPARE(window.children().size(), children);
        QVERIFY(Material::WindowStateScope::self()->current().isEmpty());
        QCOMPARE(workspaceLookups, lookups);
        QCOMPARE(prepareCalls, preparations);
        QCOMPARE(immediateRequests.size(), restores);
    }
    void topologyMonitoringFollowsActiveControllers() {
        ScopeWorkspace workspace;
        QObject interface(&workspace), output;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        output.setProperty("name", "A");
        output.setProperty("geometry", QRect(0, 0, 1280, 800));
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&output}));
        KWin::WaylandWindow first, second;
        setup(first, "org.example.StateTest.MonitorFirst");
        setup(second, "org.example.StateTest.MonitorSecond");
        MaterialTest::Bridge firstBridge, secondBridge;
        StateDecoration firstDecoration(&first, &firstBridge), secondDecoration(&second, &secondBridge);
        auto *scope = Material::WindowStateScope::self();
        QSignalSpy snapshots(scope, &Material::WindowStateScope::snapshotRequested);
        Material::configureWindowState(&firstDecoration, true);
        Material::configureWindowState(&secondDecoration, true);
        QCOMPARE(workspace.topologyListeners(), 1);
        Material::configureWindowState(&firstDecoration, false);
        QCOMPARE(workspace.topologyListeners(), 1);
        // Queue the usual topology completion, then disable the last controller.
        workspace.removeOutput(&output);
        snapshots.clear();
        Material::configureWindowState(&secondDecoration, false);
        QCOMPARE(workspace.topologyListeners(), 0);
        const auto lookups = workspaceLookups;
        output.setProperty("geometry", QRect(100, 0, 1280, 800));
        workspace.addOutput(&output);
        workspace.finish();
        QCoreApplication::processEvents();
        QVERIFY(snapshots.isEmpty());
        QCOMPARE(workspaceLookups, lookups);
        Material::configureWindowState(&firstDecoration, true);
        QCOMPARE(workspace.topologyListeners(), 1);
        QCOMPARE(scope->current(), Material::windowConfigurationScope(&workspace));
        workspace.removeOutput(&output);
        QCOMPARE(snapshots.size(), 1);
        Material::configureWindowState(&firstDecoration, false);
        QCOMPARE(workspace.topologyListeners(), 0);
        bus.unregisterObject("/KWin");
    }
    void mappedWindowStartsTrackingWithoutRestoration() {
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.AlreadyMapped." + QUuid::createUuid().toString());
        QObject currentDesktop, savedDesktop;
        const auto current = QVariant::fromValue(QList<QObject *>{&currentDesktop});
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        window.setProperty("desktops", current);
        window.setProperty("minimized", false);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&window}));
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
        const auto preparations = prepareCalls;
        const auto restores = immediateRequests.size();
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QCOMPARE(prepareCalls, preparations);
        QCOMPARE(window.property("desktops"), current);
        QVERIFY(!window.property("minimized").toBool());
        window.setProperty("frameGeometry", QRectF(400, 250, 800, 500));
        window.close();
        QCOMPARE(immediateRequests.size(), restores);
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 400);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{}));
    }
    void defaultPolicyKeepsTheOpeningDesktop() {
        QScopedValueRollback prepareAvailability(prepareAvailable, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.DefaultPolicy." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto prepared = prepareRequests.size();
        Material::configureWindowState(&decoration, true);
        window.map();
        QCOMPARE(prepareRequests.size(), prepared);
        QVERIFY(immediateRequests.last().value("rememberScreen").toBool());
        QVERIFY(!immediateRequests.last().value("rememberDesktop").toBool());
        QVERIFY(!immediateRequests.last().value("restoreContext").value<QObject *>()->property("resizeOtherTiledWindows").toBool());
    }
    void snapRestorationSettings() {
        auto defaults = Material::InternalSettingsPtr::create();
        auto exception = Material::InternalSettingsPtr::create();
        Material::SettingsProvider provider;
        QTemporaryDir directory;
        auto config = KSharedConfig::openConfig(directory.filePath("snap-exceptionsrc"), KConfig::SimpleConfig);
        for (bool enabled : {false, true}) {
            defaults->setRestoreWindowTiling(enabled);
            exception->setMask(Material::ExceptionMask::None);
            QCOMPARE(Material::cloneInternalSettings(defaults)->restoreWindowTiling(), enabled);
            QCOMPARE(provider.createMergedSettings(defaults, exception)->restoreWindowTiling(), enabled);
            exception->setMask(Material::ExceptionMask::RestoreWindowTiling);
            exception->setRestoreWindowTiling(!enabled);
            QCOMPARE(provider.createMergedSettings(defaults, exception)->restoreWindowTiling(), !enabled);
            Material::ExceptionList written, loaded;
            written.setExceptions({exception});
            written.writeConfig(config);
            loaded.readConfig(config);
            QVERIFY(loaded.exceptions().first()->mask() & Material::ExceptionMask::RestoreWindowTiling);
            QCOMPARE(loaded.exceptions().first()->restoreWindowTiling(), !enabled);

            QScopedValueRollback availability(immediateAvailable, true);
            KWin::WaylandWindow window;
            setup(window, "org.example.SnapPolicy." + QUuid::createUuid().toString());
            const auto key = Material::windowStateKey(&window);
            QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
            MaterialTest::Bridge bridge;
            StateDecoration decoration(&window, &bridge);
            Material::configureWindowState(&decoration, true, true, false, false, false, enabled);
            window.map();
            QCOMPARE(immediateRequests.last().value("restoreWindowTiling").toBool(), enabled);
            window.close();
            QVERIFY(!Material::readCurrentWindowState(key, currentScope(), true).contains("restoreWindowTiling"));
        }
    }
    void restoresWithCurrentPolicy_data() {
        QTest::addColumn<bool>("screen");
        QTest::addColumn<bool>("desktop");
        for (bool screen : {false, true}) {
            for (bool desktop : {false, true}) {
                const auto name = QStringLiteral("screen-%1-desktop-%2").arg(screen).arg(desktop);
                QTest::newRow(qPrintable(name)) << screen << desktop;
            }
        }
    }
    void restoresWithCurrentPolicy() {
        QFETCH(bool, screen);
        QFETCH(bool, desktop);
        QScopedValueRollback prepareAvailability(prepareAvailable, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Policy." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto prepared = prepareRequests.size();
        Material::configureWindowState(&decoration, true, screen, desktop);
        QCOMPARE(prepareRequests.size(), prepared + int(desktop));
        if (desktop) {
            QCOMPARE(prepareRequests.last().value("rememberScreen").toBool(), screen);
            QVERIFY(prepareRequests.last().value("rememberDesktop").toBool());
        }
        window.map();
        QCOMPARE(immediateRequests.last().value("rememberScreen").toBool(), screen);
        QCOMPARE(immediateRequests.last().value("rememberDesktop").toBool(), desktop);
        window.close();
        const auto saved = Material::readCurrentWindowState(key, currentScope(), true);
        QVERIFY(!saved.contains("rememberScreen"));
        QVERIFY(!saved.contains("rememberDesktop"));
    }
    void resizeOtherTiledWindowsPolicy() {
        QScopedValueRollback available(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ResizeOtherTiles." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        Material::configureWindowState(&decoration, true, true, false, true);
        window.map();
        auto *context = immediateRequests.last().value("restoreContext").value<QObject *>();
        QVERIFY(context->property("resizeOtherTiledWindows").toBool());
        QSignalSpy stopped(context, SIGNAL(restorationStopped()));
        Q_EMIT window.maximizedAboutToChange(3);
        QCOMPARE(stopped.count(), 1);
        QCOMPARE(window.property("maximizeMode").toInt(), 0);
        window.startInteraction();
        QCOMPARE(stopped.count(), 2);
        Material::configureWindowState(&decoration, true, true, false, false);
        QVERIFY(!context->property("resizeOtherTiledWindows").toBool());
        window.close();
        QVERIFY(!Material::readCurrentWindowState(key, scope, true).contains("resizeOtherTiledWindows"));
    }
    void turningOffDesktopBeforeMappingReleasesPreparation() {
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.DisableDesktop." + QUuid::createUuid().toString());
        QObject originalDesktop, savedDesktop;
        const auto original = QVariant::fromValue(QList<QObject *>{&originalDesktop});
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        window.setProperty("desktops", original);
        window.setProperty("minimized", false);
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QVERIFY(window.property("minimized").toBool());
        Material::configureWindowState(&decoration, true, true, false);
        QVERIFY(!window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), original);
        const auto prepared = prepareRequests.size();
        QCoreApplication::processEvents();
        window.map();
        QCOMPARE(prepareRequests.size(), prepared);
        QVERIFY(!immediateRequests.last().value("rememberDesktop").toBool());
    }
    void disablingPreparationIgnoresDeletedDesktops_data() {
        QTest::addColumn<int>("originalCount");
        QTest::newRow("all-desktops") << 0;
        QTest::newRow("only-desktop-deleted") << 1;
        QTest::newRow("one-of-two-deleted") << 2;
    }
    void disablingPreparationIgnoresDeletedDesktops() {
        QFETCH(int, originalCount);
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        NativeDesktop survivingDesktop, savedDesktop;
        auto removedDesktop = std::make_unique<NativeDesktop>();
        QList<NativeDesktop *> original;
        if (originalCount == 2) original.append(&survivingDesktop);
        if (originalCount > 0) original.append(removedDesktop.get());
        const auto saved = QVariant::fromValue(QList<NativeDesktop *>{&savedDesktop});
        QScopedValueRollback desktops(preparedDesktops, saved);
        DesktopWindow window;
        setup(window, "org.example.StateTest.DeletedDesktop." + QUuid::createUuid().toString());
        window.setProperty("desktops", QVariant::fromValue(original));
        window.setProperty("minimized", false);
        auto state = Material::captureWindowState(&window);
        state.insert("onAllDesktops", false);
        state.insert("desktopIds", QStringList{"saved"});
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), state, currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QVERIFY(window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), saved);
        removedDesktop.reset();
        Material::configureWindowState(&decoration, true, true, false);
        QVERIFY(!window.property("minimized").toBool());
        const QList<NativeDesktop *> expected = originalCount == 2 ? QList<NativeDesktop *>{&survivingDesktop} :
            originalCount == 0 ? QList<NativeDesktop *>{} : QList<NativeDesktop *>{&savedDesktop};
        QCOMPARE(window.property("desktops").value<QList<NativeDesktop *>>(), expected);
        window.map();
        QCOMPARE(window.property("desktops").value<QList<NativeDesktop *>>(), expected);
    }
    void policySettingsRoundTripAndInheritThroughExceptions() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto config = KSharedConfig::openConfig(directory.filePath("settingsrc"), KConfig::SimpleConfig);
        Material::InternalSettings settings;
        settings.setSharedConfig(config);
        settings.load();
        settings.setDefaults();
        settings.setRememberWindowState(false);
        settings.setRememberWindowScreen(false);
        settings.setRememberWindowDesktop(true);
        settings.setResizeOtherTiledWindows(true);
        settings.setUseKWinPlacementForAdditionalWindows(false);
        settings.save();
        Material::InternalSettings loaded;
        loaded.setSharedConfig(config);
        loaded.load();
        QVERIFY(!loaded.rememberWindowState());
        QVERIFY(!loaded.rememberWindowScreen());
        QVERIFY(loaded.rememberWindowDesktop());
        QVERIFY(loaded.resizeOtherTiledWindows());
        QVERIFY(!loaded.useKWinPlacementForAdditionalWindows());
        Material::SettingsProvider provider;
        auto defaults = Material::InternalSettingsPtr::create();
        defaults->setRememberWindowState(true);
        defaults->setRememberWindowScreen(false);
        defaults->setRememberWindowDesktop(true);
        defaults->setResizeOtherTiledWindows(true);
        defaults->setUseKWinPlacementForAdditionalWindows(true);
        auto exception = Material::InternalSettingsPtr::create();
        exception->setMask(Material::ExceptionMask::ExcludeWindowPosition);
        exception->setExcludeWindowPosition(true);
        const auto merged = provider.createMergedSettings(defaults, exception);
        QVERIFY(!merged->rememberWindowState());
        QVERIFY(!merged->rememberWindowScreen());
        QVERIFY(merged->rememberWindowDesktop());
        QVERIFY(merged->resizeOtherTiledWindows());
        QVERIFY(merged->useKWinPlacementForAdditionalWindows());
    }
    void lateOptionsApplyAtFirstFrame_data() {
        QTest::addColumn<bool>("enabledInitially");
        QTest::addColumn<bool>("rememberDesktop");
        for (bool enabled : {false, true}) {
            for (bool desktop : {false, true}) {
                const auto name = QStringLiteral("initially-enabled-%1-desktop-%2").arg(enabled).arg(desktop);
                QTest::newRow(qPrintable(name)) << enabled << desktop;
            }
        }
    }
    void lateOptionsApplyAtFirstFrame() {
        QFETCH(bool, enabledInitially);
        QFETCH(bool, rememberDesktop);
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        QObject currentDesktop, savedDesktop;
        currentDesktop.setProperty("id", "current");
        savedDesktop.setProperty("id", "saved");
        const auto current = QVariant::fromValue(QList<QObject *>{&currentDesktop});
        const auto saved = QVariant::fromValue(QList<QObject *>{&savedDesktop});
        QScopedValueRollback desktops(preparedDesktops, saved);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.LateDesktopOption." + QUuid::createUuid().toString());
        window.setProperty("desktops", current);
        window.setProperty("minimized", false);
        auto state = Material::captureWindowState(&window);
        state.insert("desktopIds", QStringList{"saved"});
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), state, currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, enabledInitially, true, false);
        QCoreApplication::processEvents();
        const auto calls = prepareCalls;
        Material::configureWindowState(&decoration, true, true, rememberDesktop);
        const bool preparedOnEnable = !enabledInitially && rememberDesktop;
        QCOMPARE(prepareCalls, calls + int(preparedOnEnable));
        QCOMPARE(window.property("minimized").toBool(), preparedOnEnable);
        QCOMPARE(window.property("desktops"), preparedOnEnable ? saved : current);
        window.map();
        QVERIFY(!window.property("minimized").toBool());
        QCOMPARE(immediateRequests.last().value("rememberDesktop").toBool(), rememberDesktop);
    }
    void identifiesApplicationsAndTags() {
        KWin::WaylandWindow a, b;
        setup(a, "org.example.StateTest");
        setup(b, "org.example.StateTest");
        QCOMPARE(Material::windowStateKey(&a), Material::windowStateKey(&b));
        b.setProperty("tag", "another-window");
        QVERIFY(Material::windowStateKey(&a) != Material::windowStateKey(&b));
        b.setProperty("desktopFileName", "");
        b.setProperty("resourceClass", "fallback-app");
        QVERIFY(!Material::windowStateKey(&b).isEmpty());
        b.setProperty("resourceClass", "");
        QVERIFY(Material::windowStateKey(&b).isEmpty());
    }
    void windowPositionExceptions() {
        Material::SettingsProvider provider;
        auto defaults = Material::InternalSettingsPtr::create();
        auto exception = Material::InternalSettingsPtr::create();
        exception->setExceptionPattern("org.example.Excluded");
        exception->setMask(Material::ExceptionMask::ExcludeWindowPosition);
        for (bool global : {false, true}) {
            defaults->setRememberWindowState(global);
            for (bool excluded : {false, true}) {
                exception->setExcludeWindowPosition(excluded);
                QCOMPARE(Material::cloneInternalSettings(exception)->excludeWindowPosition(), excluded);
                QCOMPARE(provider.createMergedSettings(defaults, exception)->rememberWindowState(), global && !excluded);
            }
        }
        defaults->setRememberWindowState(true);
        exception->setMask(Material::ExceptionMask::None);
        QVERIFY(provider.createMergedSettings(defaults, exception)->rememberWindowState());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto config = KSharedConfig::openConfig(directory.filePath("exceptionsrc"), KConfig::SimpleConfig);
        exception->setMask(Material::ExceptionMask::ExcludeWindowPosition);
        Material::ExceptionList list;
        for (bool excluded : {true, false}) {
            exception->setExcludeWindowPosition(excluded);
            list.setExceptions({exception});
            list.writeConfig(config);
            Material::ExceptionList loaded;
            loaded.readConfig(config);
            QCOMPARE(loaded.exceptions().size(), 1);
            QCOMPARE(loaded.exceptions().first()->excludeWindowPosition(), excluded);
            QCOMPARE(loaded.exceptions().first()->mask(), int(Material::ExceptionMask::ExcludeWindowPosition));
        }
    }
    void lateAppIdRestoresAtFirstFrameWithoutRestartingPreparation() {
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        KWin::WaylandWindow window, future;
        const QString app = "org.example.StateTest.LateAppId." + QUuid::createUuid().toString();
        setup(window, app + ".Initial");
        setup(future, app);
        future.setProperty("frameGeometry", QRectF(400, 250, 800, 500));
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&future), Material::captureWindowState(&future), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QCoreApplication::processEvents();
        const auto calls = prepareCalls;
        window.setProperty("resourceClass", app);
        window.setProperty("desktopFileName", app);
        Material::configureWindowState(&decoration, true, true, true);
        QCoreApplication::processEvents();
        QCOMPARE(prepareCalls, calls);
        const auto restores = immediateRequests.size();
        window.map();
        QCOMPARE(immediateRequests.size(), restores + 1);
        QCOMPARE(immediateRequests.last().value("position").toMap().value("x").toInt(), 400);
    }
    void capturesNativeValuesAndRoundTrips() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.RoundTrip");
        QObject output, desktop;
        output.setProperty("name", "DP-1");
        output.setProperty("geometry", QRect(1920, 0, 1280, 800));
        desktop.setProperty("id", "desktop-uuid");
        window.setProperty("output", QVariant::fromValue(&output));
        window.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        window.setProperty("maximizeMode", 3);
        window.setProperty("fullScreen", true);
        const auto state = Material::captureWindowState(&window);
        QCOMPARE(state.value("position").toMap().value("x").toDouble(), -1880);
        QVERIFY(!state.contains("geometry"));
        QVERIFY(!QJsonDocument::fromVariant(state).toJson().contains("width"));
        QVERIFY(!QJsonDocument::fromVariant(state).toJson().contains("height"));
        QCOMPARE(state.value("desktopIds").toStringList(), QStringList{"desktop-uuid"});
        QCOMPARE(state.value("outputOrigin").toMap().value("x").toDouble(), 1920);
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        const auto saved = Material::readWindowState(key, currentScope());
        QVERIFY(!saved.contains("outputName"));
        QVERIFY(!saved.contains("outputPosition"));
        QCOMPARE(saved.value("position"), state.value("position"));
        QVERIFY(!saved.contains("maximizeMode"));
        QVERIFY(!saved.contains("fullScreen"));
        QVERIFY(!Material::writeWindowState(key, {{"version", 3}, {"position", QVariantMap{{"x", 1}}}}, currentScope()));
        QCOMPARE(Material::readWindowState(key, currentScope()), saved);
    }
    void persistsOnlyExplicitAllDesktops() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.AllDesktops");
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        const auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        const auto group = KConfigGroup(config, key).group("Configurations").group(scope);
        for (bool all : {true, false}) {
            window.setProperty("onAllDesktops", all);
            QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
            const auto json = QJsonDocument::fromJson(group.readEntry("State", QByteArray())).object();
            QCOMPARE(json.contains("onAllDesktops"), all);
            if (all) QCOMPARE(json.value("onAllDesktops"), QJsonValue(true));
            QCOMPARE(Material::readWindowState(key, scope).value("onAllDesktops"), QVariant(all));
        }
    }
    void rejectsUnsupportedStateVersions() {
        const QString key = "unsupported-" + QUuid::createUuid().toString();
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Unsupported");
        const auto current = Material::captureWindowState(&window);
        auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        auto group = KConfigGroup(config, key).group("Configurations").group(currentScope());
        for (int version : {1, 2, 3, 5}) {
            auto state = current;
            state.insert("version", version);
            group.writeEntry("State", QJsonDocument::fromVariant(state).toJson(QJsonDocument::Compact));
            QVERIFY(MaterialTest::syncConfig(config));
            QVERIFY(Material::readWindowState(key, currentScope()).isEmpty());
            QVERIFY(!Material::writeWindowState(key, state, currentScope()));
        }
    }
    void capturesNativeTileBindings() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Tile");
        KWin::QuickRootTile quickRoot;
        QObject quick;
        quickRoot.bind(&quick);
        quick.setProperty("relativeGeometry", QRectF(0, 0, 0.4, 1));
        window.setProperty("tile", QVariant::fromValue(&quick));
        auto state = Material::captureWindowState(&window);
        QCOMPARE(state.value("tile").toMap().value("kind").toString(), "quick");
        QCOMPARE(state.value("tile").toMap().value("edges").toInt(), 2);
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        QCOMPARE(Material::readWindowState(key, currentScope()).value("tile"), state.value("tile"));
        QObject root, first, custom;
        root.setProperty("tiles", QVariant::fromValue(QList<QObject *>{&first, &custom}));
        custom.setProperty("parent", QVariant::fromValue(&root));
        custom.setProperty("relativeGeometry", QRectF(0.4, 0, 0.6, 1));
        window.setProperty("tile", QVariant::fromValue(&custom));
        state = Material::captureWindowState(&window);
        QCOMPARE(state.value("tile").toMap().value("kind").toString(), "custom");
        QCOMPARE(state.value("tile").toMap().value("path").toList().first().toInt(), 1);
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        QCOMPARE(Material::readWindowState(key, currentScope()).value("tile"), state.value("tile"));
    }
    void keepsTileBindingWhenCloseCleanupClearsTheProperty() {
        for (bool unsnap : {false, true}) {
            KWin::WaylandWindow window;
            setup(window, "org.example.StateTest.CloseTile." + QUuid::createUuid().toString());
            MaterialTest::Bridge bridge;
            StateDecoration decoration(&window, &bridge);
            Material::configureWindowState(&decoration, true, true, true);
            window.map();
            KWin::QuickRootTile root;
            QObject tile;
            root.bind(&tile);
            tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
            window.setProperty("tile", QVariant::fromValue(&tile));
            window.changedTile();
            window.setProperty("tile", QVariant());
            if (unsnap) window.changedTile();
            window.setProperty("deleted", true);
            window.close();
            QCOMPARE(Material::readCurrentWindowState(Material::windowStateKey(&window), currentScope(), true).contains("tile"), !unsnap);
        }
    }
    void findsNativeTileWhenRequestedTileIsInactive() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.InactiveTile");

        QObject output;
        QObject intermediate(&output);
        QObject root(&intermediate);
        KWin::Tile unrelatedTile(&root);
        KWin::Tile tile(&root);
        root.setProperty("tiles", QVariant::fromValue(QList<QObject *>{&unrelatedTile, &tile}));
        unrelatedTile.setProperty("parent", QVariant::fromValue<QObject *>(&root));
        unrelatedTile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        tile.setProperty("parent", QVariant::fromValue<QObject *>(&root));
        tile.setProperty("relativeGeometry", QRectF(0.5, 0, 0.5, 1));
        // The first descendant tile does not own this window and must be skipped.
        tile.setProperty("windows", QVariantList{QVariant::fromValue<QObject *>(&window)});

        window.setProperty("tile", QVariant::fromValue<QObject *>(nullptr));
        window.setProperty("output", QVariant::fromValue<QObject *>(&output));

        const auto state = Material::captureWindowState(&window);
        const auto tileState = state.value("tile").toMap();
        QCOMPARE(tileState.value("kind").toString(), "custom");
        QCOMPARE(tileState.value("path").toList(), QVariantList{1});
    }
    void persistsQuickTileProportions_data() {
        QTest::addColumn<int>("edges");
        QTest::addColumn<QRectF>("region");
        QTest::newRow("left") << 2 << QRectF(0, 0, 0.65, 1);
        QTest::newRow("right") << 4 << QRectF(0.65, 0, 0.35, 1);
        QTest::newRow("top") << 1 << QRectF(0, 0, 1, 0.4);
        QTest::newRow("bottom") << 8 << QRectF(0, 0.4, 1, 0.6);
        QTest::newRow("top-left") << 3 << QRectF(0, 0, 0.65, 0.4);
        QTest::newRow("top-right") << 5 << QRectF(0.65, 0, 0.35, 0.4);
        QTest::newRow("bottom-left") << 10 << QRectF(0, 0.4, 0.65, 0.6);
        QTest::newRow("bottom-right") << 12 << QRectF(0.65, 0.4, 0.35, 0.6);
    }
    void persistsQuickTileProportions() {
        QFETCH(int, edges);
        QFETCH(QRectF, region);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.TileProportions." + QUuid::createUuid().toString());
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile, edges);
        tile.setProperty("relativeGeometry", region);
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        const auto state = Material::captureWindowState(&window);
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        const auto savedTile = Material::readWindowState(key, currentScope()).value("tile").toMap();
        QCOMPARE(savedTile.value("edges").toInt(), edges);
        const auto saved = savedTile.value("region").toMap();
        QCOMPARE(saved.value("x").toDouble(), region.x());
        QCOMPARE(saved.value("y").toDouble(), region.y());
        QCOMPARE(saved.value("width").toDouble(), region.width());
        QCOMPARE(saved.value("height").toDouble(), region.height());
    }
    void preservesQuickTileModeWhenAnOuterEdgeIsResized() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.TileMode." + QUuid::createUuid().toString());
        KWin::QuickRootTile root;
        KWin::Tile tiles[8];
        QVariantList siblings;
        for (auto &tile : tiles) siblings.append(QVariant::fromValue<QObject *>(&tile));
        root.setProperty("tiles", siblings);
        tiles[0].setProperty("parent", QVariant::fromValue<QObject *>(&root));
        tiles[0].setProperty("relativeGeometry", QRectF(0, 0, 0.65, 0.85));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tiles[0]));
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
        const auto saved = Material::readWindowState(key, currentScope()).value("tile").toMap();
        QCOMPARE(saved.value("edges").toInt(), 2); // Still left, not top-left.
        QCOMPARE(saved.value("region").toMap().value("height").toDouble(), 0.85);
    }
    void rejectsInvalidQuickTileProportions() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.InvalidProportions." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        auto state = Material::captureWindowState(&window);
        for (const auto &region : QList<QVariantMap>{ {}, {{"x", 0}, {"y", 0}, {"width", 0.6}},
                {{"x", -0.1}, {"y", 0}, {"width", 0.7}, {"height", 1}},
                {{"x", 0}, {"y", 0}, {"width", 1.2}, {"height", 1}},
                {{"x", 0}, {"y", 0}, {"width", 0}, {"height", 1}},
                {{"x", 0}, {"y", 0}, {"width", 0.6}, {"height", 1.2}},
                {{"x", 0}, {"y", 0}, {"width", std::numeric_limits<double>::infinity()}, {"height", 1}}}) {
            state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2}, {"region", region}});
            QVERIFY(Material::writeWindowState(key, state, currentScope()));
            const auto saved = Material::readWindowState(key, currentScope()).value("tile").toMap();
            QCOMPARE(saved.value("kind").toString(), "quick");
            QCOMPARE(saved.value("edges").toInt(), 2);
            QVERIFY(!saved.contains("region"));
        }
    }
    void remembersResizedTileBeforeCloseCleanup_data() {
        QTest::addColumn<bool>("interactiveFinish");
        QTest::newRow("interactive-finish-before-buffer") << true;
        QTest::newRow("frame-committed") << false;
    }
    void remembersResizedTileBeforeCloseCleanup() {
        QFETCH(bool, interactiveFinish);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ResizedTileCleanup." + QUuid::createUuid().toString());
        window.setProperty("frameGeometry", QRectF(100, 100, 900, 650));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        window.map();
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        Q_EMIT window.requestedTileChanged();
        window.changedTile();
        window.setProperty("resize", true);
        window.startInteraction();
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.65, 1));
        window.setProperty("frameGeometry", QRectF(0, 0, 832, 800));
        if (!interactiveFinish) {
            Q_EMIT window.frameGeometryChanged();
            QCoreApplication::processEvents();
        }
        window.finishInteraction();
        window.setProperty("resize", false);
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::readCurrentWindowState(key, scope, true).isEmpty());
        window.setProperty("tile", QVariant::fromValue<QObject *>(nullptr));
        window.close();
        const auto saved = Material::readCurrentWindowState(key, scope, true).value("tile").toMap();
        QCOMPARE(saved.value("region").toMap().value("width").toDouble(), 0.65);
        QCOMPARE(saved.value("normalSize").toMap().value("width").toDouble(), 900);
    }
    void quickTileProportionsRequireUserResize_data() {
        QTest::addColumn<QString>("action");
        for (const auto &action : {"untouched", "layout-change", "move", "resize", "resize-no-change"})
            QTest::newRow(action) << QString::fromLatin1(action);
    }
    void quickTileProportionsRequireUserResize() {
        QFETCH(QString, action);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.TileResize." + QUuid::createUuid().toString());
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        window.map();
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        Q_EMIT window.requestedTileChanged();
        window.changedTile();
        const bool interactive = action == "move" || action.startsWith("resize");
        window.setProperty("resize", action.startsWith("resize"));
        if (interactive) window.startInteraction();
        if (action != "untouched" && action != "resize-no-change") {
            tile.setProperty("relativeGeometry", QRectF(0, 0, 0.65, 1));
            window.setProperty("frameGeometry", QRectF(0, 0, 832, 800));
            Q_EMIT window.frameGeometryChanged();
        }
        if (interactive) window.finishInteraction();
        window.setProperty("resize", false);
        window.close();
        const auto saved = Material::readCurrentWindowState(Material::windowStateKey(&window),
            currentScope(), true).value("tile").toMap();
        QCOMPARE(saved.value("edges").toInt(), 2);
        QCOMPARE(saved.contains("region"), action == "resize");
        if (action == "resize") QCOMPARE(saved.value("region").toMap().value("width").toDouble(), .65);
    }
    void resizeIndividualFrameBackToSharedTile_data() {
        QTest::addColumn<bool>("changed");
        QTest::addColumn<bool>("delayedFrame");
        QTest::newRow("resize-back") << true << false;
        QTest::newRow("resize-back-delayed-buffer") << true << true;
        QTest::newRow("no-change") << false << false;
    }
    void resizeIndividualFrameBackToSharedTile() {
        QFETCH(bool, changed);
        QFETCH(bool, delayedFrame);
        QScopedValueRollback available(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ResizeBack." + QUuid::createUuid().toString());
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, .5, 1));
        auto state = Material::captureWindowState(&window);
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2},
            {"region", QVariantMap{{"x", 0}, {"y", 0}, {"width", .65}, {"height", 1}}}});
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, state, scope));
        QScopedValueRollback hook(immediateHook, std::function<void()>([&] {
            window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
            window.setProperty("frameGeometry", QRectF(0, 0, 832, 800));
            Q_EMIT window.requestedTileChanged();
            window.changedTile();
        }));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, false, false, false, true);
        window.map();
        window.setProperty("resize", true);
        window.startInteraction();
        if (changed) {
            tile.setProperty("relativeGeometry", QRectF(0, 0, .6, 1));
            tile.setProperty("relativeGeometry", QRectF(0, 0, .5, 1));
            if (!delayedFrame) window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        }
        window.finishInteraction();
        window.setProperty("resize", false);
        if (changed && delayedFrame) window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        window.close();
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("tile").toMap().value("region").toMap().value("width").toDouble(),
            changed ? .5 : .65);
    }
    void reenableRetainsOnlyMatchingCustomTile_data() {
        QTest::addColumn<bool>("changedWhileDisabled");
        QTest::addColumn<bool>("customProportions");
        QTest::newRow("same-window") << false << true;
        QTest::newRow("changed-window") << true << true;
        QTest::newRow("standard-tile") << false << false;
    }
    void reenableRetainsOnlyMatchingCustomTile() {
        QFETCH(bool, changedWhileDisabled);
        QFETCH(bool, customProportions);
        QScopedValueRollback available(immediateAvailable, true);
        QScopedValueRollback matches(savedWindowMatches, !changedWhileDisabled);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ReenableTile." + QUuid::createUuid().toString());
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, .5, 1));
        auto state = Material::captureWindowState(&window);
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2},
            {"region", QVariantMap{{"x", 0}, {"y", 0}, {"width", .6}, {"height", 1}}},
            {"normalSize", QVariantMap{{"width", 900}, {"height", 650}}}});
        if (!customProportions) {
            auto savedTile = state.value("tile").toMap();
            savedTile.remove("region");
            state.insert("tile", savedTile);
        }
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, state, scope));
        QScopedValueRollback hook(immediateHook, std::function<void()>([&] {
            window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
            window.setProperty("frameGeometry", QRectF(0, 0, customProportions ? 768 : 640, 800));
            Q_EMIT window.requestedTileChanged();
            window.changedTile();
        }));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        window.map();
        if (customProportions) {
            window.setProperty("resize", true);
            window.startInteraction();
            tile.setProperty("relativeGeometry", QRectF(0, 0, .65, 1));
            window.setProperty("frameGeometry", QRectF(0, 0, 832, 800));
            window.finishInteraction();
            window.setProperty("resize", false);
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("tile").toMap().value("region").toMap().value("width").toDouble(), .6);
        }
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&window}));
        Material::configureWindowState(&decoration, false);
        const auto before = Material::readCurrentWindowState(key, scope, true).value("tile").toMap();
        if (customProportions) QCOMPARE(before.value("region").toMap().value("width").toDouble(), .65);
        if (changedWhileDisabled) window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        const auto frame = window.property("frameGeometry");
        const auto restores = immediateRequests.size();
        const auto matchesBefore = matchRequests.size();
        Material::configureWindowState(&decoration, true);
        QCOMPARE(matchRequests.size(), matchesBefore + 1);
        QCOMPARE(matchRequests.last().value("tile").toMap(), before);
        QCOMPARE(window.property("frameGeometry"), frame);
        QCOMPARE(immediateRequests.size(), restores);
        window.close();
        const auto saved = Material::readCurrentWindowState(key, scope, true).value("tile").toMap();
        QCOMPARE(saved.contains("region"), customProportions && !changedWhileDisabled);
        if (!changedWhileDisabled) QCOMPARE(saved, before);
    }
    void reenableRetainsCustomLayoutNormalSize_data() {
        QTest::addColumn<bool>("matches");
        QTest::newRow("compatible") << true;
        QTest::newRow("changed") << false;
    }
    void reenableRetainsCustomLayoutNormalSize() {
        QFETCH(bool, matches);
        QScopedValueRollback matching(savedWindowMatches, matches);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.CustomReenable." + QUuid::createUuid().toString());
        window.setProperty("frameGeometry", QRectF(40, 60, 900, 650));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        window.map();
        QObject root;
        KWin::Tile tile;
        root.setProperty("tiles", QVariant::fromValue(QList<QObject *>{&tile}));
        tile.setProperty("parent", QVariant::fromValue<QObject *>(&root));
        tile.setProperty("relativeGeometry", QRectF(0, 0, .5, 1));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        Q_EMIT window.requestedTileChanged();
        window.changedTile();
        window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&window}));
        Material::configureWindowState(&decoration, false);
        Material::configureWindowState(&decoration, true);
        window.close();
        const auto saved = Material::readCurrentWindowState(Material::windowStateKey(&window),
            currentScope(), true).value("tile").toMap();
        QCOMPARE(saved.value("kind").toString(), "custom");
        QCOMPARE(saved.contains("normalSize"), matches);
        if (matches) QCOMPARE(saved.value("normalSize").toMap().value("width").toInt(), 900);
    }
    void missingScriptProtectsSavedTile_data() {
        QTest::addColumn<bool>("manualResize");
        QTest::newRow("unchanged") << false;
        QTest::newRow("new-user-choice") << true;
    }
    void missingScriptProtectsSavedTile() {
        QFETCH(bool, manualResize);
        QScopedValueRollback unavailable(savedWindowMatchAvailable, false);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.NoMatchingScript." + QUuid::createUuid().toString());
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, .5, 1));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        auto state = Material::captureWindowState(&window);
        auto savedTile = state.value("tile").toMap();
        savedTile.insert("region", QVariantMap{{"x", 0}, {"y", 0}, {"width", .65}, {"height", 1}});
        savedTile.insert("normalSize", QVariantMap{{"width", 900}, {"height", 650}});
        state.insert("tile", savedTile);
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, state, scope));
        const auto before = Material::readCurrentWindowState(key, scope, true);
        defaultWorkspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&window}));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        if (manualResize) {
            window.setProperty("resize", true);
            window.startInteraction();
            tile.setProperty("relativeGeometry", QRectF(0, 0, .7, 1));
            window.setProperty("frameGeometry", QRectF(0, 0, 896, 800));
            window.finishInteraction();
        }
        window.close();
        const auto after = Material::readCurrentWindowState(key, scope, true);
        if (manualResize) {
            const auto tile = after.value("tile").toMap();
            QCOMPARE(tile.value("region").toMap().value("width").toDouble(), .7);
            QCOMPARE(tile.value("kind").toString(), "quick");
            QCOMPARE(tile.value("edges").toInt(), 2);
        } else QCOMPARE(after, before);
    }
    void savesNormalSizeOnlyWithValidTileMetadata() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.NormalSizeValidation." + QUuid::createUuid().toString());
        auto state = Material::captureWindowState(&window);
        const auto key = Material::windowStateKey(&window);
        const QVariantMap size{{"width", 900.5}, {"height", 650.25}};
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2}, {"normalSize", size}});
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        QCOMPARE(Material::readCurrentWindowState(key, currentScope(), true).value("tile").toMap().value("normalSize").toMap(), size);
        for (const auto &bad : {QVariantMap{{"width", 0}, {"height", 500}}, QVariantMap{{"width", -1}, {"height", 500}}, QVariantMap{{"width", 900}}}) {
            state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2}, {"normalSize", bad}});
            QVERIFY(Material::writeWindowState(key, state, currentScope()));
            QVERIFY(!Material::readWindowState(key, currentScope()).value("tile").toMap().contains("normalSize"));
        }
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 6}, {"normalSize", size}});
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        QVERIFY(!Material::readWindowState(key, currentScope()).contains("tile"));
    }
    void remembersNormalSizeAcrossTilingAndMaximizing_data() {
        QTest::addColumn<bool>("maximizeFirst");
        QTest::newRow("normal-to-tile") << false;
        QTest::newRow("maximize-to-tile") << true;
    }
    void remembersNormalSizeAcrossTilingAndMaximizing() {
        QFETCH(bool, maximizeFirst);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.NormalSize." + QUuid::createUuid().toString());
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        window.setProperty("frameGeometry", QRectF(100, 100, 900, 650));
        Q_EMIT window.frameGeometryChanged();
        QCoreApplication::processEvents();
        if (maximizeFirst) {
            Q_EMIT window.maximizedAboutToChange(3);
            Q_EMIT window.frameGeometryAboutToChange();
            window.setProperty("frameGeometry", QRectF(0, 0, 1280, 800));
            Q_EMIT window.frameGeometryChanged();
            window.setProperty("maximizeMode", 3);
            Q_EMIT window.maximizedChanged();
            QCoreApplication::processEvents();
            Q_EMIT window.maximizedAboutToChange(0);
        }
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        Q_EMIT window.frameGeometryAboutToChange();
        Q_EMIT window.requestedTileChanged();
        window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        Q_EMIT window.frameGeometryChanged();
        if (maximizeFirst) {
            window.setProperty("maximizeMode", 0);
            Q_EMIT window.maximizedChanged();
        }
        window.changedTile();
        QCoreApplication::processEvents();
        window.close();
        auto state = Material::readCurrentWindowState(Material::windowStateKey(&window), currentScope(), true);
        QCOMPARE(state.value("tile").toMap().value("normalSize").toMap(), (QVariantMap{{"width", 900}, {"height", 650}}));
        // A tile-to-tile resize must preserve the original normal dimensions.
        window.setProperty("frameGeometry", QRectF(0, 0, 450, 800));
        Q_EMIT window.frameGeometryChanged();
        window.changedTile();
        QCoreApplication::processEvents();
        window.close();
        QCOMPARE(Material::readCurrentWindowState(Material::windowStateKey(&window), currentScope(), true).value("tile"), state.value("tile"));
        // After unsnapping, normal sizes can change again and floating saves
        // must never acquire dimensions from this observer.
        window.setProperty("tile", QVariant::fromValue<QObject *>(nullptr));
        Q_EMIT window.frameGeometryAboutToChange();
        Q_EMIT window.requestedTileChanged();
        QCoreApplication::processEvents(); // Still tiled until the client commits.
        window.setProperty("frameGeometry", QRectF(150, 150, 900, 650));
        Q_EMIT window.frameGeometryChanged();
        window.changedTile();
        QCoreApplication::processEvents();
        window.close();
        state = Material::readCurrentWindowState(Material::windowStateKey(&window), currentScope(), true);
        QVERIFY(!state.contains("tile"));
        QVERIFY(!state.contains("normalSize"));
        QVERIFY(!state.contains("width"));
    }
    void preservesStoredNormalSizeDuringRestore() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.SeededNormalSize." + QUuid::createUuid().toString());
        window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        const QVariantMap size{{"width", 900}, {"height", 650}};
        auto state = Material::captureWindowState(&window);
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2}, {"normalSize", size}});
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, state, currentScope()));
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        immediateAvailable = true;
        immediateHook = [&] {
            // Simulate the synchronous request followed by its eventual commit.
            Q_EMIT window.frameGeometryAboutToChange();
            window.setProperty("frameGeometry", QRectF(0, 0, 900, 650));
            Q_EMIT window.frameGeometryChanged();
            window.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
            Q_EMIT window.frameGeometryAboutToChange();
            Q_EMIT window.requestedTileChanged();
            window.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
            Q_EMIT window.frameGeometryChanged();
            window.changedTile();
        };
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        immediateHook = {};
        QCoreApplication::processEvents();
        window.close();
        QCOMPARE(Material::readCurrentWindowState(key, currentScope(), true).value("tile").toMap().value("normalSize").toMap(), size);
    }
    void newSiblingSizeHint_data() {
        QTest::addColumn<QString>("scenario");
        for (const auto *scenario : {"snapshot-retry", "matching", "different-size", "different-identity", "excluded-source", "special-target", "fixed-target", "uncommitted-source", "ambiguous-source", "kwin-placement", "kwin-placement-retry", "kwin-placement-retry-target-closed", "kwin-placement-retry-late-tag",
                                     "kwin-placement-retry-scope-change", "kwin-placement-retry-late-sibling", "kwin-placement-retry-sibling-closed"})
            QTest::newRow(scenario) << QString::fromLatin1(scenario);
    }
    void newSiblingSizeHint() {
        QFETCH(QString, scenario);
        QObject output, workspace;
        const bool snapshotRetry = scenario == "snapshot-retry";
        if (snapshotRetry || scenario.startsWith("kwin-placement")) workspace.setProperty("screens", defaultWorkspace.property("screens"));
        QScopedValueRollback restoreWorkspace(testWorkspace, &workspace);
        KWin::WaylandWindow source, target;
        const auto app = "org.example.StateTest.Sibling." + QUuid::createUuid().toString();
        const bool lateTag = scenario == "kwin-placement-retry-late-tag";
        setup(source, app);
        setup(target, app);
        if (lateTag) source.setProperty("tag", "main");
        source.setProperty("resizeable", true);
        target.setProperty("resizeable", scenario != "fixed-target");
        workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{}));
        MaterialTest::Bridge sourceBridge, targetBridge;
        StateDecoration sourceDecoration(&source, &sourceBridge), targetDecoration(&target, &targetBridge);
        Material::configureWindowState(&sourceDecoration, true, true, true);
        source.map();
        workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&source}));
        KWin::QuickRootTile root;
        KWin::Tile tile;
        root.bind(&tile);
        tile.setProperty("relativeGeometry", QRectF(0, 0, 0.5, 1));
        source.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
        Q_EMIT source.frameGeometryAboutToChange();
        Q_EMIT source.requestedTileChanged();
        source.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
        Q_EMIT source.frameGeometryChanged();
        if (scenario != "uncommitted-source") source.changedTile();
        QCoreApplication::processEvents();
        target.setProperty("frameGeometry", QRectF(100, 100, scenario == "different-size" ? 700 : 640, 800));
        if (scenario == "different-identity") target.setProperty("tag", "another-window");
        if (scenario == "excluded-source") Material::configureWindowState(&sourceDecoration, false);
        if (scenario == "special-target") target.setProperty("maximizeMode", 3);
        KWin::WaylandWindow extra;
        MaterialTest::Bridge extraBridge;
        StateDecoration extraDecoration(&extra, &extraBridge);
        if (scenario == "ambiguous-source") {
            setup(extra, app);
            extra.setProperty("resizeable", true);
            extra.setProperty("frameGeometry", QRectF(100, 100, 1000, 700));
            Material::configureWindowState(&extraDecoration, true, true, true);
            extra.map();
            extra.setProperty("tile", QVariant::fromValue<QObject *>(&tile));
            Q_EMIT extra.frameGeometryAboutToChange();
            Q_EMIT extra.requestedTileChanged();
            extra.setProperty("frameGeometry", QRectF(0, 0, 640, 800));
            Q_EMIT extra.frameGeometryChanged();
            extra.changedTile();
            QCoreApplication::processEvents();
            workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&source, &extra}));
        }
        const bool keepPlacement = scenario.startsWith("kwin-placement");
        const bool delayedScript = snapshotRetry || scenario.startsWith("kwin-placement-retry");
        if (keepPlacement) {
            auto saved = Material::captureWindowState(&target);
            saved.insert("position", QVariantMap{{"x", 999}, {"y", 500}});
            saved.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 4}});
            QVERIFY(Material::writeWindowState(Material::windowStateKey(&source), saved, currentScope()));
        }
        const bool lateSibling = scenario == "kwin-placement-retry-late-sibling";
        if (lateSibling) workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{}));
        QScopedValueRollback availability(immediateAvailable, !delayedScript);
        const auto count = immediateRequests.size();
        Material::configureWindowState(&targetDecoration, true, true, true, false, keepPlacement);
        if (lateTag) target.setProperty("tag", "main");
        auto stacking = workspace.property("stackingOrder").toList();
        stacking.append(QVariant::fromValue<QObject *>(&target));
        workspace.setProperty("stackingOrder", stacking);
        target.map();
        if (snapshotRetry) {
            const auto scope = currentScope();
            const auto key = Material::windowStateKey(&target);
            QVERIFY(Material::snapshotWindowStates(scope, {}));
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 100);
            const auto calls = immediateCalls;
            QTRY_VERIFY(immediateCalls > calls);
            target.setProperty("frameGeometry", QRectF(300, 200, 640, 800));
            target.close();
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 300);
            return;
        }
        if (delayedScript) {
            QCOMPARE(immediateRequests.size(), count);
            if (lateSibling || scenario == "kwin-placement-retry-scope-change") {
                const auto before = currentScope();
                output.setProperty("name", "replacement");
                output.setProperty("geometry", QRect(0, 0, 1920, 1080));
                workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&output}));
                const auto after = Material::windowConfigurationScope(&workspace);
                QVERIFY(before != after);
                const auto key = Material::windowStateKey(&target);
                auto state = Material::captureWindowState(&target);
                state.insert("position", QVariantMap{{"x", 400}, {"y", 300}});
                QVERIFY(Material::writeWindowState(key, state, after));
                const auto saved = Material::readWindowState(key, after);
                QVERIFY(QMetaObject::invokeMethod(Material::WindowStateScope::self(), "changed", Qt::DirectConnection));
                QCOMPARE(currentScope(), after);
                if (lateSibling) workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&source, &target}));
                const auto calls = immediateCalls;
                QTRY_VERIFY(immediateCalls > calls);
                target.close();
                QCOMPARE(Material::readWindowState(key, after), saved);
                return;
            }
            if (lateTag || scenario == "kwin-placement-retry-target-closed") {
                target.close();
                const auto saved = Material::readCurrentWindowState(Material::windowStateKey(&target), currentScope(), true);
                QCOMPARE(saved.value("position").toMap(), (QVariantMap{{"x", 100}, {"y", 100}}));
                return;
            }
            if (scenario == "kwin-placement-retry-sibling-closed") {
                source.close();
                source.setProperty("deleted", true);
                workspace.setProperty("stackingOrder", QVariant::fromValue(QList<QObject *>{&target}));
                immediateAvailable = true;
                QTest::qWait(300); // Let the already scheduled 250 ms retry run.
                QCOMPARE(immediateRequests.size(), count);
                return;
            }
            immediateAvailable = true;
            QTRY_COMPARE(immediateRequests.size(), count + 1);
        }
        if (scenario == "matching" || keepPlacement) {
            QCOMPARE(immediateRequests.size(), count + 1);
            QCOMPARE(immediateRequests.last().value("keepKWinPlacement").toBool(), keepPlacement);
            if (keepPlacement) {
                QCOMPARE(immediateRequests.last().value("position").toMap(), (QVariantMap{{"x", 100}, {"y", 100}}));
                QVERIFY(!immediateRequests.last().contains("tile"));
            }
            const auto hint = immediateRequests.last().value("inheritedTileSize").toMap();
            QCOMPARE(hint.value("normalSize").toMap(), (QVariantMap{{"width", 800}, {"height", 500}}));
            QCOMPARE(hint.value("tileSize").toMap(), (QVariantMap{{"width", 640}, {"height", 800}}));
            // A live sibling can provide this information before any close/save.
            if (!keepPlacement) QVERIFY(Material::readCurrentWindowState(Material::windowStateKey(&source), currentScope(), true).isEmpty());
        } else {
            QCOMPARE(immediateRequests.size(), count);
        }
    }
    void decorationlessControllerRespectsConflict_data() {
        QTest::addColumn<bool>("blocked");
        QTest::addColumn<bool>("snapshot");
        QTest::addColumn<bool>("existingState");
        for (bool blocked : {false, true}) for (bool snapshot : {false, true}) for (bool existing : {false, true}) {
            const auto name = QStringLiteral("%1-%2-%3").arg(blocked ? "blocked" : "normal", snapshot ? "snapshot" : "close", existing ? "existing" : "new");
            QTest::newRow(qPrintable(name)) << blocked << snapshot << existing;
        }
    }
    void decorationlessControllerRespectsConflict() {
        QFETCH(bool, blocked);
        QFETCH(bool, snapshot);
        QFETCH(bool, existingState);
        auto kwin = KSharedConfig::openConfig("kwinrc");
        auto plugins = kwin->group("Plugins");
        const auto original = plugins.readEntry("rememberwindowpositionsEnabled", QVariant());
        const auto restore = qScopeGuard([&] {
            if (original.isValid()) plugins.writeEntry("rememberwindowpositionsEnabled", original);
            else plugins.deleteEntry("rememberwindowpositionsEnabled");
            MaterialTest::syncConfig(kwin);
        });
        plugins.writeEntry("rememberwindowpositionsEnabled", false);
        MaterialTest::syncConfig(kwin);
        auto *provider = Material::SettingsProvider::self();
        provider->reconfigure();
        QScopedValueRollback available(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.DecorationlessConflict." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        if (existingState) QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
        const auto before = Material::readCurrentWindowState(key, scope, true);
        MaterialTest::Bridge bridge;
        auto decoration = std::make_unique<StateDecoration>(&window, &bridge);
        Material::configureWindowState(decoration.get(), true);
        window.map();
        decoration.reset();
        plugins.writeEntry("rememberwindowpositionsEnabled", blocked);
        MaterialTest::syncConfig(kwin);
        QTRY_COMPARE(provider->rememberWindowPositionsEnabled(), blocked);
        window.setProperty("frameGeometry", QRectF(120, 150, 900, 700));
        if (snapshot) QVERIFY(Material::snapshotWindowStates(scope, {}));
        else window.close();
        const auto after = Material::readCurrentWindowState(key, scope, true);
        if (blocked) QCOMPARE(after, before);
        else QCOMPARE(after.value("position").toMap().value("x").toDouble(), 120);
        if (blocked && snapshot) {
            plugins.writeEntry("rememberwindowpositionsEnabled", false);
            MaterialTest::syncConfig(kwin);
            QTRY_VERIFY(!provider->rememberWindowPositionsEnabled());
            window.close();
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toDouble(), 120);
        }
    }
    void legacyMigrationRespectsConflict() {
        auto kwin = KSharedConfig::openConfig("kwinrc");
        auto plugins = kwin->group("Plugins");
        const auto original = plugins.readEntry("rememberwindowpositionsEnabled", QVariant());
        auto *provider = Material::SettingsProvider::self();
        const auto restore = qScopeGuard([&] {
            if (original.isValid()) plugins.writeEntry("rememberwindowpositionsEnabled", original);
            else plugins.deleteEntry("rememberwindowpositionsEnabled");
            MaterialTest::syncConfig(kwin);
            provider->reconfigure();
        });
        plugins.writeEntry("rememberwindowpositionsEnabled", false);
        MaterialTest::syncConfig(kwin);
        provider->reconfigure();
        ScopeWorkspace workspace;
        QObject output;
        output.setProperty("name", "A");
        output.setProperty("geometry", QRect(0, 0, 1280, 800));
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&output}));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback available(immediateAvailable, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.LegacyConflict." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        MaterialTest::Bridge bridge;
        auto decoration = std::make_unique<StateDecoration>(&window, &bridge);
        Material::configureWindowState(decoration.get(), true);
        window.map();
        decoration.reset();
        plugins.writeEntry("rememberwindowpositionsEnabled", true);
        MaterialTest::syncConfig(kwin);
        QTRY_VERIFY(provider->rememberWindowPositionsEnabled());
        output.setProperty("geometry", QRect(0, 0, 1920, 1080));
        const auto scope = Material::windowConfigurationScope(&workspace);
        const auto legacy = Material::windowConfigurationScope(&workspace, true);
        auto old = Material::captureWindowState(&window);
        old.insert("version", 3);
        old.insert("outputPosition", old.take("outputOrigin"));
        const auto saved = QJsonDocument::fromVariant(old).toJson(QJsonDocument::Compact);
        auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        auto group = KConfigGroup(config, key).group("Configurations").group(legacy);
        group.writeEntry("State", saved);
        QVERIFY(MaterialTest::syncConfig(config));
        QVERIFY(QMetaObject::invokeMethod(Material::WindowStateScope::self(), "changed", Qt::DirectConnection));
        QVERIFY(Material::readWindowState(key, scope).isEmpty());
        QCOMPARE(group.readEntry("State", QByteArray()), saved);
        plugins.writeEntry("rememberwindowpositionsEnabled", false);
        MaterialTest::syncConfig(kwin);
        QTRY_VERIFY(!provider->rememberWindowPositionsEnabled());
        window.close();
        QVERIFY(Material::readWindowState(key, scope).isEmpty());
        QCOMPARE(group.readEntry("State", QByteArray()), saved);
    }
    void savesOnlyOnCloseAndSurvivesDecorationRemoval() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Close." + QUuid::createUuid().toString());
        MaterialTest::Bridge bridge;
        auto *decoration = new StateDecoration(&window, &bridge);
        Material::configureWindowState(decoration, true, true, true);
        const auto key = Material::windowStateKey(&window);
        QCoreApplication::processEvents();
        QVERIFY(Material::readCurrentWindowState(key, currentScope(), true).isEmpty());
        window.setProperty("frameGeometry", QVariant::fromValue(NativeRectangle{120, 150, 900, 700}));
        QVERIFY(Material::readCurrentWindowState(key, currentScope(), true).isEmpty());
        delete decoration;
        window.close();
        // Direct connection: no event loop iteration is needed to persist state.
        QCOMPARE(Material::readCurrentWindowState(key, currentScope(), true).value("position").toMap().value("x").toDouble(), 120);
    }
    void disabledNeverRestoresOrWrites() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Disabled." + QUuid::createUuid().toString());
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
        const auto saved = Material::readWindowState(key, currentScope());
        const auto count = immediateRequests.size();
        Material::configureWindowState(&decoration, false);
        window.map();
        QCoreApplication::processEvents();
        QCOMPARE(immediateRequests.size(), count);
        window.setProperty("frameGeometry", QRectF(200, 200, 1000, 700));
        window.close();
        QCOMPARE(Material::readWindowState(key, currentScope()), saved);
    }
    void restoresOnceAndRespectsDisabling() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Restore." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = immediateRequests.size();
        Material::configureWindowState(&decoration, true, true, true);
        QCoreApplication::processEvents();
        QCOMPARE(immediateRequests.size(), count); // Wait for the first committed buffer.
        window.map();
        QTRY_COMPARE(immediateRequests.size(), count + 1);
        Material::configureWindowState(&decoration, true, true, true);
        QCoreApplication::processEvents();
        QCOMPARE(immediateRequests.size(), count + 1);
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        const auto saved = Material::readCurrentWindowState(key, currentScope(), true);
        Material::configureWindowState(&decoration, false);
        window.setProperty("frameGeometry", QRectF(200, 200, 1000, 700));
        window.close();
        QCOMPARE(Material::readCurrentWindowState(key, currentScope(), true), saved);
    }
    void retriesWhenSynchronousScriptBecomesAvailable() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Retry." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = immediateRequests.size();
        immediateAvailable = false;
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        QCOMPARE(immediateRequests.size(), count);
        immediateAvailable = true;
        QTRY_COMPARE(immediateRequests.size(), count + 1);
    }
    void userInteractionCancelsPendingRestore_data() {
        QTest::addColumn<QRectF>("geometry");
        QTest::newRow("move") << QRectF(200, 150, 800, 500);
        QTest::newRow("resize") << QRectF(40, 60, 1000, 700);
    }
    void userInteractionCancelsPendingRestore() {
        QFETCH(QRectF, geometry);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Cancel." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = immediateRequests.size();
        immediateAvailable = false;
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        window.startInteraction();
        window.setProperty("frameGeometry", geometry);
        window.finishInteraction();
        immediateAvailable = true;
        QTest::qWait(600);
        QCOMPARE(immediateRequests.size(), count);
        QCOMPARE(window.property("frameGeometry").toRectF(), geometry);
        // Cancellation affects only restoration, not saving the user's choice.
        window.close();
        const auto saved = Material::readCurrentWindowState(key, currentScope(), true).value("position").toMap();
        QCOMPARE(saved.value("x").toDouble(), geometry.x());
        QCOMPARE(saved.value("y").toDouble(), geometry.y());
    }
    void applicationGeometryChangeDoesNotCancelPendingRestore() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.AppMove." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = immediateRequests.size();
        immediateAvailable = false;
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        window.setProperty("frameGeometry", QRectF(100, 100, 900, 600));
        immediateAvailable = true;
        QTRY_COMPARE(immediateRequests.size(), count + 1);
    }
    void doesNotRetryExecutionFailure() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Failure." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = immediateRequests.size();
        immediateAvailable = true;
        immediateSucceeds = false;
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        immediateSucceeds = true;
        QCOMPARE(immediateRequests.size(), count + 1);
        QTest::qWait(600);
        QCOMPARE(immediateRequests.size(), count + 1);
    }
    void preservesPreviousStateWhenRestoreFails_data() {
        QTest::addColumn<bool>("available");
        QTest::addColumn<bool>("manual");
        QTest::addColumn<bool>("snapshot");
        for (bool available : {false, true}) {
            for (bool manual : {false, true}) {
                for (bool snapshot : {false, true}) {
                    const auto name = QStringLiteral("%1-%2-%3").arg(available ? "execution-failed" : "unavailable",
                        manual ? "user-moved" : "untouched", snapshot ? "snapshot" : "close");
                    QTest::newRow(qPrintable(name)) << available << manual << snapshot;
                }
            }
        }
    }
    void preservesPreviousStateWhenRestoreFails() {
        QFETCH(bool, available);
        QFETCH(bool, manual);
        QFETCH(bool, snapshot);
        QScopedValueRollback restoreAvailability(immediateAvailable, available);
        QScopedValueRollback restoreSuccess(immediateSucceeds, false);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ProtectSaved." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        auto state = Material::captureWindowState(&window);
        state.insert("tile", QVariantMap{{"kind", "quick"}, {"edges", 2},
            {"normalSize", QVariantMap{{"width", 900}, {"height", 650}}}});
        QVERIFY(Material::writeWindowState(key, state, scope));
        const auto saved = Material::readCurrentWindowState(key, scope, true);
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        // KWin/app startup placement is not a manual user decision.
        window.setProperty("frameGeometry", QRectF(300, 200, 800, 500));
        window.map();
        if (manual) {
            window.startInteraction();
            window.setProperty("frameGeometry", QRectF(500, 400, 900, 650));
            window.finishInteraction();
        }
        if (snapshot) Material::snapshotWindowStates(scope, {});
        else window.close();
        if (manual) {
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 500);
            QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("y").toInt(), 400);
        } else {
            QCOMPARE(Material::readCurrentWindowState(key, scope, true), saved);
        }
    }
    void newWindowStillSavesWithoutScript() {
        QScopedValueRollback restoreAvailability(immediateAvailable, false);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.NewWithoutScript." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        Material::snapshotWindowStates(scope, {});
        QVERIFY(!Material::readCurrentWindowState(key, scope, true).isEmpty());
        // A snapshot created by this same new window must not prevent its
        // later close from recording the final placement.
        window.setProperty("frameGeometry", QRectF(300, 200, 800, 500));
        window.close();
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 300);
    }
    void siblingWindowsSaveInClosingOrder_data() {
        QTest::addColumn<bool>("available");
        QTest::addColumn<bool>("savedBeforeOpening");
        QTest::addColumn<bool>("snapshot");
        for (bool available : {false, true}) {
            for (bool saved : {false, true}) {
                for (bool snapshot : {false, true}) {
                    const auto name = QStringLiteral("%1-%2-%3").arg(available ? "script" : "no-script",
                        saved ? "existing" : "new", snapshot ? "snapshot" : "close");
                    QTest::newRow(qPrintable(name)) << available << saved << snapshot;
                }
            }
        }
    }
    void siblingWindowsSaveInClosingOrder() {
        QFETCH(bool, available);
        QFETCH(bool, savedBeforeOpening);
        QFETCH(bool, snapshot);
        QScopedValueRollback restoreAvailability(immediateAvailable, available);
        QScopedValueRollback restoreSuccess(immediateSucceeds, true);
        KWin::WaylandWindow first, last;
        const QString app = "org.example.StateTest.SiblingSave." + QUuid::createUuid().toString();
        setup(first, app);
        setup(last, app);
        const auto key = Material::windowStateKey(&first);
        const auto scope = currentScope();
        if (savedBeforeOpening) QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&first), scope));
        const auto initial = Material::readCurrentWindowState(key, scope, true);
        MaterialTest::Bridge firstBridge, lastBridge;
        StateDecoration firstDecoration(&first, &firstBridge), lastDecoration(&last, &lastBridge);
        Material::configureWindowState(&firstDecoration, true, true, true);
        Material::configureWindowState(&lastDecoration, true, true, true);
        first.map();
        last.map();
        // App/KWin placement without a manual move or resize.
        first.setProperty("frameGeometry", QRectF(300, 200, 800, 500));
        last.setProperty("frameGeometry", QRectF(500, 400, 800, 500));
        first.close();
        first.setProperty("deleted", true);
        if (snapshot) Material::snapshotWindowStates(scope, {});
        last.close();
        const auto saved = Material::readCurrentWindowState(key, scope, true);
        if (savedBeforeOpening && !available) QCOMPARE(saved, initial);
        else QCOMPARE(saved.value("position").toMap().value("x").toInt(), 500);
    }
    void snapshotBatchesWindowsAndCloseStillSyncs() {
        const auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        QVERIFY(MaterialTest::syncConfig(config));
        const auto scope = currentScope();
        KWin::WaylandWindow windows[3];
        MaterialTest::Bridge bridges[3];
        QStringList keys;
        std::vector<std::unique_ptr<StateDecoration>> decorations;
        for (int i = 0; i < 3; ++i) {
            setup(windows[i], "org.example.StateTest.Batch." + QUuid::createUuid().toString());
            windows[i].setProperty("frameGeometry", QRectF(100 + i * 50, 80, 800, 500));
            keys.append(Material::windowStateKey(&windows[i]));
            decorations.push_back(std::make_unique<StateDecoration>(&windows[i], &bridges[i]));
            Material::configureWindowState(decorations.back().get(), true);
            windows[i].map();
        }
        const auto diskState = [&](const QString &key) {
            KConfig disk(config->name(), KConfig::SimpleConfig);
            const auto group = KConfigGroup(&disk, key).group("LastPrimary").group(Material::WindowStateScope::self()->desktopScope());
            return QJsonDocument::fromJson(group.readEntry("State", QByteArray())).object().toVariantMap();
        };
        bool dirtyDuringSnapshot = false;
        int queued = 0, onDiskDuringSnapshot = 0;
        QObject observer;
        connect(Material::WindowStateScope::self(), &Material::WindowStateScope::snapshotRequested, &observer,
            [&](const QString &, const QVariantMap &) {
                dirtyDuringSnapshot = config->isDirty();
                for (const auto &key : keys) {
                    queued += !Material::readCurrentWindowState(key, scope, true).isEmpty();
                    onDiskDuringSnapshot += !diskState(key).isEmpty();
                }
            });
        QVERIFY(Material::snapshotWindowStates(scope, {}));
        QVERIFY(dirtyDuringSnapshot);
        QCOMPARE(queued, 3);
        QCOMPARE(onDiskDuringSnapshot, 0);
        QVERIFY(!config->isDirty());
        for (int i = 0; i < 3; ++i)
            QCOMPARE(diskState(keys[i]).value("position").toMap().value("x").toInt(), 100 + i * 50);
        windows[0].setProperty("frameGeometry", QRectF(400, 200, 800, 500));
        windows[0].close();
        QVERIFY(!config->isDirty());
        QCOMPARE(diskState(keys[0]).value("position").toMap().value("x").toInt(), 400);
    }
    void successfulRestoreStillSavesCurrentState() {
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        QScopedValueRollback restoreSuccess(immediateSucceeds, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.SaveAfterRestore." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto scope = currentScope();
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        window.setProperty("frameGeometry", QRectF(600, 450, 800, 500));
        Material::snapshotWindowStates(scope, {});
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 600);
        window.setProperty("frameGeometry", QRectF(620, 470, 800, 500));
        window.close();
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 620);
    }
    void restoresBeforeMappingSignalReturns() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Immediate." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        const auto immediate = immediateRequests.size();
        immediateAvailable = true;
        window.map();
        // No processEvents/QTRY: complete before the compositor can render.
        QCOMPARE(immediateRequests.size(), immediate + 1);
        QCoreApplication::processEvents();
        QCOMPARE(immediateRequests.size(), immediate + 1);
    }
    void preparesDesktopBeforeMappingAndReleasesGuard() {
        for (bool initiallyMinimized : {false, true}) {
            KWin::WaylandWindow window;
            setup(window, "org.example.StateTest.Prepare." + QUuid::createUuid().toString());
            window.setProperty("minimized", initiallyMinimized);
            QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
            MaterialTest::Bridge bridge;
            StateDecoration decoration(&window, &bridge);
            QScopedValueRollback available(prepareAvailable, true);
            QScopedValueRollback minimizes(prepareMinimizes, true);
            QScopedValueRollback restoreAvailability(immediateAvailable, true);
            const auto count = prepareRequests.size();
            Material::configureWindowState(&decoration, true, true, true);
            QCOMPARE(prepareRequests.size(), count + 1); // Already prepared, no event loop.
            QVERIFY(window.property("minimized").toBool());
            window.map();
            QCOMPARE(window.property("minimized").toBool(), initiallyMinimized);
            QCoreApplication::processEvents();
            QCOMPARE(prepareRequests.size(), count + 1); // No late preparation after map.
        }
    }
    void disablingBeforeMappingCancelsPreparation() {
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.CancelPrepare." + QUuid::createUuid().toString());
        QObject oldDesktop, newDesktop;
        const auto original = QVariant::fromValue(QList<QObject *>{&oldDesktop});
        window.setProperty("desktops", original);
        window.setProperty("minimized", false);
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&newDesktop}));
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailability(immediateAvailable, true);
        Material::configureWindowState(&decoration, true, true, true);
        QVERIFY(window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), preparedDesktops);
        Material::configureWindowState(&decoration, false);
        QVERIFY(!window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), original);
        const auto count = immediateRequests.size();
        window.map();
        QCoreApplication::processEvents();
        QCOMPARE(immediateRequests.size(), count);
    }
    void retriesPreparationWhenScriptStartsBeforeMapping() {
        QScopedValueRollback available(prepareAvailable, false);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.LatePrepare." + QUuid::createUuid().toString());
        window.setProperty("minimized", false);
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QCoreApplication::processEvents();
        const auto count = prepareCalls;
        prepareAvailable = true;
        QTRY_VERIFY_WITH_TIMEOUT(window.property("minimized").toBool(), 500);
        QCOMPARE(prepareCalls, count + 1);
        QTest::qWait(120);
        QCOMPARE(prepareCalls, count + 1);
        window.map();
        QVERIFY(!window.property("minimized").toBool());
    }
    void preparationStopsAtLifecycleBoundary() {
        for (int action = 0; action < 4; ++action) {
            QScopedValueRollback available(prepareAvailable, false);
            KWin::WaylandWindow window;
            setup(window, "org.example.StateTest.StopPrepare." + QUuid::createUuid().toString());
            QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
            MaterialTest::Bridge bridge;
            StateDecoration decoration(&window, &bridge);
            Material::configureWindowState(&decoration, true, true, true);
            QCoreApplication::processEvents();
            const auto count = prepareCalls;
            if (action == 0) window.map();
            if (action == 1) Material::configureWindowState(&decoration, false);
            if (action == 2) window.startInteraction();
            if (action == 3) window.close();
            prepareAvailable = true;
            QTest::qWait(120);
            QCOMPARE(prepareCalls, count);
        }
    }
    void preparationFailureIsNotRetried() {
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback succeeds(prepareSucceeds, false);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.FailedPrepare." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = prepareCalls;
        Material::configureWindowState(&decoration, true, true, true);
        QTest::qWait(120);
        QCOMPARE(prepareCalls, count + 1);
    }
    void preparationRetriesHaveABoundedBudget() {
        QScopedValueRollback available(prepareAvailable, false);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.PrepareBudget." + QUuid::createUuid().toString());
        QVERIFY(Material::writeWindowState(Material::windowStateKey(&window), Material::captureWindowState(&window), currentScope()));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        const auto count = prepareCalls;
        Material::configureWindowState(&decoration, true, true, true);
        QTRY_COMPARE_WITH_TIMEOUT(prepareCalls, count + 100, 6500);
        prepareAvailable = true;
        QTest::qWait(120);
        QCOMPARE(prepareCalls, count + 100);
    }
    void configurationIdentityAndScopedStorage() {
        ScopeWorkspace workspace;
        QObject a, b, desktop;
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        desktop.setProperty("id", "desktop-1");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        workspace.setProperty("desktopGridWidth", 1);
        workspace.setProperty("desktopGridHeight", 1);
        const auto ab = Material::windowConfigurationScope(&workspace);
        QVERIFY(!ab.isEmpty());
        a.setProperty("manufacturer", "New manufacturer");
        a.setProperty("model", "New model");
        a.setProperty("serialNumber", "New serial");
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        a.setProperty("name", "C");
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        a.setProperty("name", "A");
        a.setProperty("geometry", QRect(0, 0, 1024, 768));
        QVERIFY(Material::windowConfigurationScope(&workspace) != ab);
        a.setProperty("geometry", QRect(0, 0, 1280, 800));
        a.setProperty("devicePixelRatio", 2.0);
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        a.setProperty("devicePixelRatio", 1.0);
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&b, &a}));
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        workspace.setProperty("currentDesktop", QVariant::fromValue(&desktop));
        desktop.setProperty("name", "renamed");
        QCOMPARE(Material::windowConfigurationScope(&workspace), ab);
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        const auto onlyA = Material::windowConfigurationScope(&workspace);
        QVERIFY(onlyA != ab);
        workspace.setProperty("desktopGridHeight", 2);
        QVERIFY(Material::windowConfigurationScope(&workspace) != onlyA);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Scopes." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        const auto original = Material::captureWindowState(&window);
        QVERIFY(Material::writeWindowState(key, original, ab));
        QVERIFY(Material::readWindowState(key, onlyA).isEmpty());
        window.setProperty("frameGeometry", QRectF(200, 100, 900, 600));
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), onlyA));
        QCOMPARE(Material::readWindowState(key, ab).value("position"), original.value("position"));
        QCOMPARE(Material::readWindowState(key, onlyA).value("position").toMap().value("x").toInt(), 200);
        const auto unscoped = key + "-unscoped";
        QVERIFY(!Material::writeWindowState(unscoped, original, {}));
        QVERIFY(Material::readWindowState(key, {}).isEmpty());
        QVERIFY(!KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"))->hasGroup(unscoped));
    }
    void legacyScopeUsesStableTopologySnapshot() {
        ScopeWorkspace workspace;
        QObject output;
        output.setProperty("name", "A");
        output.setProperty("geometry", QRect(0, 0, 1280, 800));
        output.setProperty("serialNumber", "Original");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&output}));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        const auto scope = tracker->current();
        const auto legacy = Material::windowConfigurationScope(&workspace, true);
        QCOMPARE(scope, Material::windowConfigurationScope(&workspace));
        output.setProperty("serialNumber", "Replacement");
        QVERIFY(Material::windowConfigurationScope(&workspace, true) != legacy);
        QCOMPARE(tracker->legacyFor(scope), legacy);
        QCOMPARE(tracker->legacyFor(scope), legacy);
        QVERIFY(tracker->legacyFor(scope + "-unrelated").isEmpty());
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        QCOMPARE(tracker->current(), scope);
        QCOMPARE(tracker->legacyFor(scope), Material::windowConfigurationScope(&workspace, true));
    }
    void sharedScreenOrigin() {
        ScopeWorkspace workspace;
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QObject a, b;
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(0, 0, 1920, 1080));
        const auto screens = QVariant::fromValue(QList<QObject *>{&a, &b});
        workspace.setProperty("screens", screens);
        workspace.setProperty("screenOrder", screens);
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        const auto scope = tracker->current();
        KWin::WaylandWindow window;
        setup(window, "org.example.SharedOrigin");
        window.setProperty("output", QVariant::fromValue(&b));
        const auto saved = Material::captureWindowState(&window);
        QCOMPARE(saved.value("outputOrigin").toMap(), tracker->origin("B"));
        QVERIFY(tracker->origin("B") != tracker->primaryOrigin());
        workspace.setProperty("screenOrder", QVariant::fromValue(QList<QObject *>{&b, &a}));
        Q_EMIT workspace.screenOrderChanged();
        QTRY_VERIFY(tracker->current() != scope);
        QCOMPARE(tracker->primaryOrigin().value("width").toInt(), 1920);
    }
    void primaryOrderAndFallback() {
        ScopeWorkspace workspace;
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QObject a, b, c;
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(1280, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(0, 0, 1280, 800));
        c.setProperty("name", "C"); c.setProperty("geometry", QRect(2560, 0, 1280, 800));
        const auto screens = QVariant::fromValue(QList<QObject *>{&a, &b, &c});
        workspace.setProperty("screens", screens);
        workspace.setProperty("screenOrder", screens);
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        const auto scope = tracker->current();
        workspace.setProperty("screenOrder", QVariant::fromValue(QList<QObject *>{&a, &c, &b}));
        QCOMPARE(Material::windowConfigurationScope(&workspace), scope);
        QSignalSpy snapshots(tracker, &Material::WindowStateScope::snapshotRequested);
        Q_EMIT workspace.screenOrderChanged();
        QCOMPARE(snapshots.size(), 0);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Primary." + QUuid::createUuid().toString());
        const auto key = Material::windowStateKey(&window);
        window.setProperty("output", QVariant::fromValue(&a));
        window.setProperty("frameGeometry", QRectF(1380, 50, 640, 480));
        const auto state = Material::captureWindowState(&window);
        QVERIFY(Material::writeWindowState(key, state, scope));
        QVERIFY(Material::readWindowState(key, scope).isEmpty());
        auto unknown = state;
        unknown.insert("outputName", "removed");
        unknown.insert("outputOrigin", tracker->origin("B"));
        QVERIFY(Material::writeWindowState(key, unknown, scope));
        workspace.setProperty("screenOrder", QVariantList{});
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        QVERIFY(tracker->primaryOrigin().isEmpty());
        QVERIFY(Material::writeWindowState(key, state, tracker->current()));
        workspace.setProperty("screenOrder", screens);
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        QCOMPARE(tracker->current(), scope);
        // Clear the unknown-role exact entry by re-saving on primary.
        QVERIFY(Material::writeWindowState(key, state, scope));
        QVERIFY(Material::readWindowState(key, scope).isEmpty());
        QVERIFY(Material::writeWindowState(key + "-secondary", state, scope));
        window.setProperty("output", QVariant::fromValue(&b));
        const auto secondaryState = Material::captureWindowState(&window);
        QVERIFY(Material::writeWindowState(key + "-secondary", secondaryState, scope));
        QCOMPARE(Material::readCurrentWindowState(key + "-secondary", scope, true).value("outputOrigin").toMap().value("x").toInt(), 0);
        QVERIFY(Material::writeWindowState(key + "-secondary-only", secondaryState, scope));
        workspace.setProperty("screenOrder", QVariant::fromValue(QList<QObject *>{&b, &a, &c}));
        Q_EMIT workspace.screenOrderChanged();
        QCOMPARE(snapshots.size(), 1);
        QTRY_VERIFY(tracker->current() != scope);
        const auto swapped = Material::readCurrentWindowState(key, tracker->current(), true);
        QCOMPARE(swapped.value("position"), state.value("position"));
        QCOMPARE(swapped.value("outputOrigin").toMap().value("x").toInt(), 0);
        QCOMPARE(swapped.value("position").toMap().value("x").toInt(), 100);
        // A window previously saved on primary keeps that primary placement on other layouts,
        // while a window saved only on secondary has no primary placement.
        QCOMPARE(Material::readCurrentWindowState(key + "-secondary", tracker->current(), true), swapped);
        QVERIFY(Material::readCurrentWindowState(key + "-secondary-only", tracker->current(), true).isEmpty());
        QVERIFY(Material::readWindowState(key, tracker->current()).isEmpty());
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&b}));
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        const auto single = tracker->current();
        QVERIFY(Material::readCurrentWindowState(key + "-secondary-only", single, true).isEmpty());
        auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        auto exact = KConfigGroup(config, key).group("Configurations").group(single);
        for (const auto *field : {"desktopIds", "outputOrigin", "position"}) {
            auto incomplete = state;
            incomplete.remove(field);
            exact.writeEntry("State", QJsonDocument::fromVariant(incomplete).toJson());
            QVERIFY(Material::readWindowState(key, single).isEmpty());
            QCOMPARE(Material::readCurrentWindowState(key, single, true), swapped);
        }
        auto malformed = state;
        malformed.insert("outputPosition", state.value("outputOrigin"));
        exact.writeEntry("State", QJsonDocument::fromVariant(malformed).toJson());
        QCOMPARE(Material::readCurrentWindowState(key, single, true), swapped);
        malformed = state;
        malformed.insert("desktopIds", QVariantList{42});
        exact.writeEntry("State", QJsonDocument::fromVariant(malformed).toJson());
        QCOMPARE(Material::readCurrentWindowState(key, single, true), swapped);
        malformed = state;
        malformed.insert("position", QVariantMap{{"x", "100"}, {"y", 20}});
        exact.writeEntry("State", QJsonDocument::fromVariant(malformed).toJson());
        QCOMPARE(Material::readCurrentWindowState(key, single, true), swapped);
        exact.writeEntry("State", QByteArray("{broken"));
        QVERIFY(MaterialTest::syncConfig(config));
        const auto fallback = Material::readCurrentWindowState(key, single, true);
        QCOMPARE(fallback.value("position"), state.value("position"));
        QCOMPARE(fallback.value("outputOrigin").toMap().value("x").toInt(), 0);
        QVERIFY(Material::readWindowState(key, single).isEmpty());
        workspace.setProperty("desktopGridWidth", 2);
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        QVERIFY(Material::readCurrentWindowState(key, tracker->current(), true).isEmpty());
        workspace.setProperty("desktopGridWidth", QVariant());
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        window.setProperty("frameGeometry", QRectF(220, 100, 640, 480));
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), single));
        QVERIFY(Material::readWindowState(key, single).isEmpty());
        QCOMPARE(Material::readCurrentWindowState(key, single, true).value("position").toMap().value("x").toInt(), 220);
        // Switching back to the previously known three-screen layout follows the updated primary placement.
        workspace.setProperty("screens", screens);
        workspace.setProperty("screenOrder", screens);
        QVERIFY(QMetaObject::invokeMethod(tracker, "changed", Qt::DirectConnection));
        QCOMPARE(tracker->current(), scope);
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("position").toMap().value("x").toInt(), 220);
        QCOMPARE(Material::readCurrentWindowState(key, scope, true).value("outputOrigin").toMap().value("x").toInt(), 1280);
        // Returning a secondary window to primary clears its layout override.
        window.setProperty("output", QVariant::fromValue(&a));
        window.setProperty("frameGeometry", QRectF(1580, 120, 640, 480));
        QVERIFY(Material::writeWindowState(key + "-secondary", Material::captureWindowState(&window), scope));
        QVERIFY(Material::readWindowState(key + "-secondary", scope).isEmpty());
        QCOMPARE(Material::readCurrentWindowState(key + "-secondary", scope, true).value("position").toMap().value("x").toInt(), 300);
    }
    void migratesLegacyConfigurationState_data() {
        QTest::addColumn<bool>("physical");
        QTest::addColumn<int>("destinationX");
        QTest::newRow("release") << true << 0;
        QTest::newRow("connector") << false << 0;
        QTest::newRow("release-reconnected") << true << 1920;
        QTest::newRow("connector-reconnected") << false << 1920;
    }
    void migratesLegacyConfigurationState() {
        QFETCH(bool, physical);
        QFETCH(int, destinationX);
        ScopeWorkspace workspace;
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QObject a, b;
        a.setProperty("name", "A");
        a.setProperty("geometry", QRect(destinationX, 0, 1920, 1080));
        b.setProperty("name", "B");
        b.setProperty("geometry", QRect(0, 0, 1920, 1080));
        QList<QObject *> screens{&a};
        if (destinationX) screens.prepend(&b);
        workspace.setProperty("screens", QVariant::fromValue(screens));
        workspace.setProperty("screenOrder", QVariant::fromValue(screens));
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        const auto scope = tracker->current();
        const auto legacy = tracker->legacyFor(scope, physical);
        QVERIFY(scope != legacy);
        QVERIFY(tracker->legacyFor(scope, !physical) != legacy);
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.Migration." + QUuid::createUuid().toString());
        window.setProperty("output", QVariant::fromValue(&a));
        const auto key = Material::windowStateKey(&window);
        const auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        auto groups = KConfigGroup(config, key).group("Configurations");
        auto old = Material::captureWindowState(&window);
        old.insert("version", 3);
        old.remove("outputOrigin");
        // A manual move while B was disconnected used A's temporary origin.
        const int sourceX = destinationX ? 0 : 1280;
        const QVariantMap source{{"x", sourceX}, {"y", 0}};
        old.insert("position", QVariantMap{{"x", sourceX + 40}, {"y", 60}});
        old.insert("outputPosition", source);
        const auto json = QJsonDocument::fromVariant(old).toJson(QJsonDocument::Compact);
        groups.group(legacy).writeEntry("State", json);
        QVERIFY(MaterialTest::syncConfig(config));
        QVERIFY(Material::readWindowState(key, scope).isEmpty());
        if (physical) groups.group(scope).writeEntry("State", QByteArray(R"({"version":4,"position":{"x":1}})"));
        if (!physical) groups.group(scope).writeEntry("State", QByteArray(R"({"version":4,"position":{"x":1,"y":2}})"));
        const auto migrated = Material::readCurrentWindowState(key, scope);
        QCOMPARE(migrated.value("position").toMap(), (QVariantMap{{"x", 40}, {"y", 60}}));
        QCOMPARE(migrated.value("version").toInt(), 4);
        QVERIFY(!migrated.contains("outputPosition"));
        QVERIFY(!migrated.contains("outputName"));
        QCOMPARE(migrated.value("outputOrigin").toMap(), (QVariantMap{{"x", destinationX}, {"y", 0}}));
        QCOMPARE(Material::readWindowState(key, scope), migrated);
        KConfig disk(config->name(), KConfig::SimpleConfig);
        const auto persisted = KConfigGroup(&disk, key).group("Configurations");
        QVERIFY(persisted.group(scope).hasKey("State"));
        const auto stored = persisted.group(scope).readEntry("State", QByteArray());
        QVERIFY(!stored.contains("outputName"));
        QVERIFY(!stored.contains("outputPosition"));
        QVERIFY(!persisted.group(legacy).hasKey("State"));
        groups.group(legacy).writeEntry("State", json);
        window.setProperty("frameGeometry", QRectF(destinationX + 200, 100, 800, 500));
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), scope));
        QCOMPARE(Material::readCurrentWindowState(key, scope).value("position").toMap().value("x").toInt(), 200);
        QVERIFY(groups.group(legacy).hasKey("State"));
    }
    void primarySwapDuringStartup_data() {
        QTest::addColumn<bool>("success");
        QTest::addColumn<bool>("manual");
        QTest::newRow("failed") << false << false;
        QTest::newRow("manual-after-failure") << false << true;
        QTest::newRow("successful") << true << false;
    }
    void primarySwapDuringStartup() {
        QFETCH(bool, success);
        QFETCH(bool, manual);
        ScopeWorkspace workspace;
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback available(immediateAvailable, true);
        QScopedValueRollback restored(immediateSucceeds, success);
        QObject a, b;
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        const auto screens = QVariant::fromValue(QList<QObject *>{&a, &b});
        workspace.setProperty("screens", screens);
        workspace.setProperty("screenOrder", screens);
        auto *tracker = Material::WindowStateScope::self();
        tracker->retain();
        const auto release = qScopeGuard([tracker] { tracker->release(); });
        KWin::WaylandWindow window;
        setup(window, "org.example.Swap." + QUuid::createUuid().toString());
        window.setProperty("output", QVariant::fromValue(&a));
        const auto key = Material::windowStateKey(&window);
        const auto before = tracker->current();
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), before));
        const auto original = Material::readCurrentWindowState(key, before, true);
        QVERIFY(Material::readWindowState(key, before).isEmpty());
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        workspace.setProperty("screenOrder", QVariant::fromValue(QList<QObject *>{&b, &a}));
        Q_EMIT workspace.screenOrderChanged();
        QTRY_VERIFY(tracker->current() != before);
        const auto after = tracker->current();
        window.setProperty("output", QVariant::fromValue(&b));
        window.setProperty("frameGeometry", QRectF(1500, 90, 640, 480));
        const auto requests = immediateRequests.size();
        window.map();
        QCOMPARE(immediateRequests.size(), requests + 1);
        QCOMPARE(immediateRequests.last().value("outputOrigin").toMap().value("x").toInt(), 1280);
        if (manual) {
            window.startInteraction();
            window.setProperty("frameGeometry", QRectF(1600, 100, 640, 480));
            window.stepInteraction();
            window.finishInteraction();
        }
        window.close();
        QVERIFY(Material::readWindowState(key, before).isEmpty());
        QVERIFY(Material::readWindowState(key, after).isEmpty());
        const auto saved = Material::readCurrentWindowState(key, after, true);
        if (success || manual) {
            QCOMPARE(saved.value("position").toMap().value("x").toInt(), manual ? 320 : 220);
        } else {
            QCOMPARE(saved.value("position"), original.value("position"));
        }
    }
    void reloadsStateWhenOpeningConfigurationChanges_data() {
        QTest::addColumn<int>("phase");
        QTest::addColumn<bool>("hasState");
        for (int phase : {1, 2}) {
            for (bool hasState : {false, true}) {
                const QByteArray name = QByteArray::number(phase) + (hasState ? "-saved" : "-missing");
                QTest::newRow(name.constData()) << phase << hasState;
            }
        }
    }
    void reloadsStateWhenOpeningConfigurationChanges() {
        QFETCH(int, phase); // First frame or full-restore retry.
        QFETCH(bool, hasState);
        ScopeWorkspace workspace;
        QObject interface(&workspace), a, b, originalDesktop, savedDesktop;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback available(prepareAvailable, true);
        QScopedValueRollback minimizes(prepareMinimizes, true);
        QScopedValueRollback restoreAvailable(immediateAvailable, phase != 2);
        QScopedValueRollback desktops(preparedDesktops, QVariant::fromValue(QList<QObject *>{&savedDesktop}));
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        originalDesktop.setProperty("id", "original");
        savedDesktop.setProperty("id", "saved");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&originalDesktop, &savedDesktop}));
        workspace.setProperty("currentDesktop", QVariant::fromValue(&originalDesktop));
        const auto before = currentScope();
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ChangeWhileOpening." + QUuid::createUuid().toString());
        const auto original = QVariant::fromValue(QList<QObject *>{&originalDesktop});
        window.setProperty("desktops", original);
        window.setProperty("minimized", false);
        const auto key = Material::windowStateKey(&window);
        auto state = Material::captureWindowState(&window);
        state.insert("position", QVariantMap{{"x", 110}, {"y", 90}});
        QVERIFY(Material::writeWindowState(key, state, before));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        QVERIFY(window.property("minimized").toBool());
        QCOMPARE(window.property("desktops"), preparedDesktops);
        if (phase == 2) window.map();
        const auto prepareCount = prepareRequests.size();
        const auto restoreCount = immediateRequests.size();
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        workspace.finish();
        const auto after = currentScope();
        QVERIFY(before != after);
        if (hasState) {
            state.insert("position", QVariantMap{{"x", 330}, {"y", 190}});
            QVERIFY(Material::writeWindowState(key, state, after));
        }
        immediateAvailable = true;
        if (phase != 2) window.map();
        if (phase == 2) QTest::qWait(350);
        QCOMPARE(prepareRequests.size(), prepareCount);
        QCOMPARE(immediateRequests.size(), restoreCount + (hasState ? 1 : 0));
        if (hasState) {
            QCOMPARE(immediateRequests.last().value("position").toMap().value("x").toInt(), 330);
        } else {
            QCOMPARE(window.property("desktops"), original);
        }
        QVERIFY(!window.property("minimized").toBool());
        // Merely looking up a different scope must not modify either state.
        QCOMPARE(Material::readWindowState(key, before).value("position").toMap().value("x").toInt(), 110);
        QCOMPARE(Material::readWindowState(key, after).isEmpty(), !hasState);
        bus.unregisterObject("/KWin");
    }
    void siblingWindowsSaveAfterConfigurationChange_data() {
        QTest::addColumn<bool>("screenChange");
        QTest::addColumn<bool>("savedInNewScope");
        QTest::addColumn<bool>("available");
        for (bool screen : {false, true}) {
            for (bool saved : {false, true}) {
                for (bool available : {false, true}) {
                    const auto name = QStringLiteral("%1-%2-%3").arg(screen ? "screens" : "desktops",
                        saved ? "existing" : "empty", available ? "script" : "no-script");
                    QTest::newRow(qPrintable(name)) << screen << saved << available;
                }
            }
        }
    }
    void siblingWindowsSaveAfterConfigurationChange() {
        QFETCH(bool, screenChange);
        QFETCH(bool, savedInNewScope);
        QFETCH(bool, available);
        ScopeWorkspace workspace;
        QObject interface(&workspace), a, b, desktop, otherDesktop;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback restoreAvailability(immediateAvailable, available);
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        desktop.setProperty("id", "desktop");
        otherDesktop.setProperty("id", "other");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        KWin::WaylandWindow first, last;
        const QString app = "org.example.StateTest.SiblingScope." + QUuid::createUuid().toString();
        setup(first, app);
        setup(last, app);
        const auto key = Material::windowStateKey(&first);
        const auto before = currentScope();
        MaterialTest::Bridge firstBridge, lastBridge;
        StateDecoration firstDecoration(&first, &firstBridge), lastDecoration(&last, &lastBridge);
        Material::configureWindowState(&firstDecoration, true, true, true);
        Material::configureWindowState(&lastDecoration, true, true, true);
        first.map();
        last.map();
        if (screenChange) workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        else workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop, &otherDesktop}));
        const auto after = Material::windowConfigurationScope(&workspace);
        QVERIFY(before != after);
        if (savedInNewScope) QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&first), after));
        const auto protectedState = Material::readWindowState(key, after);
        if (screenChange) {
            workspace.removeOutput(&b);
            workspace.finish();
        } else {
            Q_EMIT workspace.desktopsChanged();
        }
        QCOMPARE(currentScope(), after);
        first.setProperty("frameGeometry", QRectF(300, 200, 800, 500));
        last.setProperty("frameGeometry", QRectF(500, 400, 800, 500));
        first.close();
        first.setProperty("deleted", true);
        if (!savedInNewScope) QCOMPARE(Material::readCurrentWindowState(key, after, true).value("position").toMap().value("x").toInt(), 300);
        last.close();
        const auto saved = Material::readCurrentWindowState(key, after, true);
        if (savedInNewScope) QCOMPARE(saved, protectedState);
        else QCOMPARE(saved.value("position").toMap().value("x").toInt(), 500);
        bus.unregisterObject("/KWin");
    }
    void manualPlacementAfterOutputRemoval_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<bool>("anotherChange");
        QTest::addColumn<bool>("failedInitialRestore");
        for (const auto &action : {"untouched", "application", "no-step", "move", "move-with-grid-change", "resize", "both", "before-removal"}) {
            for (bool anotherChange : {false, true}) {
                for (bool failed : {false, true}) {
                    const QByteArray name = QByteArray(action) + (anotherChange ? "-then-topology" : "-then-close")
                        + (failed ? "-failed-initial-restore" : "-new");
                    QTest::newRow(name.constData()) << QString::fromLatin1(action) << anotherChange << failed;
                }
            }
        }
    }
    void manualPlacementAfterOutputRemoval() {
        QFETCH(QString, action);
        QFETCH(bool, anotherChange);
        QFETCH(bool, failedInitialRestore);
        ScopeWorkspace workspace;
        QObject interface(&workspace), a, b, desktop;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback available(immediateAvailable, !failedInitialRestore);
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(1920, 0, 1920, 1080));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(0, 0, 1920, 1080));
        desktop.setProperty("id", "desktop");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.setProperty("screenOrder", QVariant::fromValue(QList<QObject *>{&b, &a}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        workspace.setProperty("desktopGridWidth", 1);
        workspace.setProperty("desktopGridHeight", 1);
        KWin::WaylandWindow window;
        const QString app = "org.example.StateTest.ManualAfterRemoval." + QUuid::createUuid().toString();
        setup(window, app);
        window.setProperty("output", QVariant::fromValue(&b));
        window.setProperty("frameGeometry", QRectF(110, 90, 640, 480));
        const auto key = Material::windowStateKey(&window);
        const auto ab = currentScope();
        if (failedInitialRestore) QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), ab));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        if (action == "before-removal") {
            window.startInteraction();
            window.setProperty("frameGeometry", QRectF(150, 90, 640, 480));
            window.stepInteraction();
            window.finishInteraction();
        }
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        const bool gridChanged = action == "move-with-grid-change";
        workspace.removeOutput(&b);
        if (gridChanged) workspace.setProperty("desktopGridWidth", 3);
        const auto onB = Material::readCurrentWindowState(key, ab, true);
        QVERIFY(Material::readWindowState(key, ab).isEmpty());
        QCOMPARE(onB.value("outputOrigin").toMap().value("x").toInt(), 0);
        a.setProperty("geometry", QRect(0, 0, 1920, 1080));
        window.setProperty("output", QVariant::fromValue(&a));
        window.setProperty("frameGeometry", QRectF(110, 90, 640, 480));
        workspace.finish();
        const auto onlyA = currentScope();
        QVERIFY(ab != onlyA);
        const bool manual = action == "move" || gridChanged || action == "resize" || action == "both";
        if (manual || action == "no-step") window.startInteraction();
        if (manual || action == "application") {
            const bool move = action != "resize";
            const bool resize = action != "move" && !gridChanged;
            window.setProperty("frameGeometry", QRectF(move ? 315 : 110, move ? 210 : 90,
                resize ? 900 : 640, resize ? 650 : 480));
            Q_EMIT window.frameGeometryChanged();
        }
        if (manual) window.stepInteraction();
        if (manual || action == "no-step") window.finishInteraction();
        QVERIFY(Material::readWindowState(key, ab).isEmpty()); // No writes while interacting.
        if (anotherChange) {
            Q_EMIT workspace.desktopLayoutChanged();
            workspace.setProperty("desktopGridWidth", 2);
            QCoreApplication::processEvents();
        }
        window.close();
        window.setProperty("deleted", true);
        const auto saved = Material::readWindowState(key, ab);
        if (manual) {
            QCOMPARE(saved.value("outputOrigin").toMap().value("x").toInt(), 1920);
            QCOMPARE(saved.value("position").toMap().value("x").toInt(), action == "resize" ? 110 : 315);
            QVERIFY(!saved.contains("normalSize"));
            QVERIFY(!saved.contains("size"));
        } else QVERIFY(saved.isEmpty());
        if (manual && !failedInitialRestore) {
            // A new layout should use the actual primary save, even though
            // the manual move also rewrote the exact two-screen placement.
            workspace.setProperty("desktopGridWidth", 1);
            a.setProperty("geometry", QRect(0, 0, 1600, 900));
            workspace.finish();
            const auto fallback = Material::readCurrentWindowState(key, currentScope(), true);
            const int expectedX = (gridChanged || action == "resize") ? 110 : 315;
            QCOMPARE(fallback.value("position").toMap().value("x").toInt(), expectedX);
        }
        // Reconnect with the original layout and check which output is restored.
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        a.setProperty("geometry", QRect(1920, 0, 1920, 1080));
        workspace.setProperty("desktopGridWidth", 1);
        workspace.addOutput(&b);
        workspace.finish();
        QCOMPARE(currentScope(), ab);
        KWin::WaylandWindow reopened;
        setup(reopened, app);
        MaterialTest::Bridge reopenedBridge;
        StateDecoration reopenedDecoration(&reopened, &reopenedBridge);
        const auto restores = immediateRequests.size();
        immediateAvailable = true;
        Material::configureWindowState(&reopenedDecoration, true, true, true);
        reopened.map();
        QCOMPARE(immediateRequests.size(), restores + 1);
        QCOMPARE(immediateRequests.last().value("outputOrigin").toMap().value("x").toInt(), manual ? 1920 : 0);
        bus.unregisterObject("/KWin");
    }
    void saveAuthorizationIsScoped_data() {
        QTest::addColumn<bool>("restored");
        QTest::addColumn<bool>("manualInNewScope");
        QTest::addColumn<bool>("snapshot");
        QTest::addColumn<bool>("screenChange");
        for (bool restored : {false, true}) {
            for (bool manual : {false, true}) {
                for (bool snapshot : {false, true}) {
                    for (bool screen : {false, true}) {
                        const auto name = QStringLiteral("%1-%2-%3-%4").arg(restored ? "restored" : "user-moved",
                            manual ? "new-user-move" : "automatic", snapshot ? "snapshot" : "close", screen ? "screens" : "desktops");
                        QTest::newRow(qPrintable(name)) << restored << manual << snapshot << screen;
                    }
                }
            }
        }
    }
    void saveAuthorizationIsScoped() {
        QFETCH(bool, restored);
        QFETCH(bool, manualInNewScope);
        QFETCH(bool, snapshot);
        QFETCH(bool, screenChange);
        ScopeWorkspace workspace;
        QObject interface(&workspace), a, b, desktop, otherDesktop;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        QScopedValueRollback wrapper(testWorkspace, static_cast<QObject *>(&workspace));
        QScopedValueRollback available(immediateAvailable, restored);
        QScopedValueRollback succeeds(immediateSucceeds, true);
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        desktop.setProperty("id", "desktop");
        otherDesktop.setProperty("id", "other");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        const auto before = currentScope();
        KWin::WaylandWindow window;
        setup(window, "org.example.StateTest.ScopePermission." + QUuid::createUuid().toString());
        window.setProperty("output", QVariant::fromValue(&a));
        window.setProperty("frameGeometry", QRectF(100, 80, 640, 480));
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::writeWindowState(key, Material::captureWindowState(&window), before));
        // A separate, pre-existing state belongs to the future configuration.
        if (screenChange) workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        else workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop, &otherDesktop}));
        const auto after = Material::windowConfigurationScope(&workspace);
        QVERIFY(before != after);
        auto protectedState = Material::captureWindowState(&window);
        protectedState.insert("position", QVariantMap{{"x", screenChange ? 220 : 500}, {"y", 180}});
        protectedState.insert("outputName", screenChange ? "B" : "A");
        protectedState.insert("outputOrigin", QVariantMap{{"x", screenChange ? 1280 : 0}, {"y", 0}});
        protectedState.insert("desktopIds", QStringList{screenChange ? "desktop" : "other"});
        QVERIFY(Material::writeWindowState(key, protectedState, after));
        protectedState = Material::readWindowState(key, after);
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true);
        window.map();
        if (!restored) {
            window.startInteraction();
            window.setProperty("frameGeometry", QRectF(300, 200, 640, 480));
            window.stepInteraction();
            window.finishInteraction();
        }
        const auto beforeDesktopScope = Material::WindowStateScope::self()->desktopScope();
        if (screenChange) {
            workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
            workspace.addOutput(&b);
            workspace.finish();
        } else {
            workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop, &otherDesktop}));
            Q_EMIT workspace.desktopLayoutChanged();
            Q_EMIT workspace.desktopsChanged();
        }
        QCOMPARE(currentScope(), after);
        // The original scope remains writable after its restore/user action.
        const auto config = KSharedConfig::openStateConfig(QStringLiteral("material-window-staterc"));
        const auto beforeSaved = QJsonDocument::fromJson(
            KConfigGroup(config, key).group("LastPrimary").group(beforeDesktopScope).readEntry("State", QByteArray())).object().toVariantMap();
        QCOMPARE(beforeSaved.value("position").toMap().value("x").toInt(), restored ? 100 : 300);
        QVERIFY(Material::readWindowState(key, before).isEmpty());
        window.setProperty("frameGeometry", QRectF(400, 250, 640, 480));
        if (manualInNewScope) {
            window.startInteraction();
            window.setProperty("frameGeometry", QRectF(500, 350, 640, 480));
            window.stepInteraction();
            window.finishInteraction();
        }
        if (snapshot) Material::snapshotWindowStates(after, {});
        else window.close();
        const auto saved = Material::readCurrentWindowState(key, after, true);
        if (manualInNewScope) QCOMPARE(saved.value("position").toMap().value("x").toInt(), 500);
        else QCOMPARE(saved, protectedState);
        window.setProperty("deleted", true);
        bus.unregisterObject("/KWin");
    }
    void snapshotsBeforeOutputEvacuation() {
        ScopeWorkspace workspace;
        QObject interface(&workspace), a, b, desktop;
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/KWin", &interface));
        a.setProperty("name", "A"); a.setProperty("geometry", QRect(0, 0, 1280, 800));
        b.setProperty("name", "B"); b.setProperty("geometry", QRect(1280, 0, 1280, 800));
        desktop.setProperty("id", "desktop-1");
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.setProperty("desktops", QVariant::fromValue(QList<QObject *>{&desktop}));
        testWorkspace = &workspace;
        KWin::WaylandWindow window;
        const QString app = "org.example.StateTest.Unplug." + QUuid::createUuid().toString();
        setup(window, app);
        window.setProperty("output", QVariant::fromValue(&b));
        window.setProperty("frameGeometry", QRectF(1390, 90, 640, 480));
        MaterialTest::Bridge bridge;
        StateDecoration decoration(&window, &bridge);
        Material::configureWindowState(&decoration, true, true, true);
        window.map();
        const auto ab = Material::windowConfigurationScope(&workspace);
        const auto key = Material::windowStateKey(&window);
        QVERIFY(Material::readWindowState(key, ab).isEmpty());
        // KWin changes its output list, announces removal, then moves windows.
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a}));
        workspace.removeOutput(&b);
        window.setProperty("output", QVariant::fromValue(&a));
        window.setProperty("frameGeometry", QRectF(110, 90, 640, 480));
        workspace.finish();
        const auto onlyA = Material::windowConfigurationScope(&workspace);
        window.close();
        window.setProperty("deleted", true);
        QCOMPARE(Material::readWindowState(key, ab).value("outputOrigin").toMap().value("x").toInt(), 1280);
        QCOMPARE(Material::readWindowState(key, ab).value("position").toMap().value("x").toInt(), 110);
        QVERIFY(Material::readWindowState(key, onlyA).isEmpty());
        QCOMPARE(Material::readCurrentWindowState(key, onlyA, true).value("outputOrigin").toMap().value("x").toInt(), 0);
        workspace.setProperty("screens", QVariant::fromValue(QList<QObject *>{&a, &b}));
        workspace.addOutput(&b);
        workspace.finish();
        KWin::WaylandWindow reopened;
        setup(reopened, app);
        MaterialTest::Bridge reopenedBridge;
        StateDecoration reopenedDecoration(&reopened, &reopenedBridge);
        immediateAvailable = true;
        Material::configureWindowState(&reopenedDecoration, true, true, true);
        reopened.map();
        QCOMPARE(immediateRequests.last().value("outputOrigin").toMap().value("x").toInt(), 1280);
        QCOMPARE(immediateRequests.last().value("position").toMap().value("x").toInt(), 110);
        testWorkspace = nullptr;
        bus.unregisterObject("/KWin");
    }
};

QTEST_MAIN(WindowStateTest)
#include "WindowStateTest.moc"
