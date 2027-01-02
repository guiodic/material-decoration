// SPDX-License-Identifier: GPL-2.0-or-later
#include "WindowStateScope.h"
#include "WindowState.h"
#include "TilingController.h"

#include <QCoreApplication>
#include <QRectF>
#include <tuple>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QJsonDocument>
#include <QMetaMethod>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace Material
{
namespace
{
QVariantMap configuration(const QObject *workspace)
{
    if (!workspace) return {};
    QVariantList screens;
    for (const auto &value : workspace->property("screens").toList()) {
        if (auto *screen = value.value<QObject *>()) {
            auto row = windowRectangle(screen->property("geometry"));
            row.insert("name", screen->property("name").toString());
            for (const char *name : {"manufacturer", "model", "serialNumber"})
                row.insert(QLatin1String(name), screen->property(name).toString());
            const auto scale = screen->property("devicePixelRatio");
            row.insert("scale", scale.isValid() ? scale.toDouble() : 1.0);
            screens.append(row);
        }
    }
    if (screens.isEmpty()) return {};
    std::sort(screens.begin(), screens.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("name").toString() < b.toMap().value("name").toString();
    });
    QStringList desktops;
    for (const auto &value : workspace->property("desktops").toList()) {
        if (auto *desktop = value.value<QObject *>()) desktops.append(desktop->property("id").toString());
    }
    return {{"screens", screens}, {"desktops", desktops},
            {"columns", workspace->property("desktopGridWidth").toInt()}, {"rows", workspace->property("desktopGridHeight").toInt()}};
}

QVariantMap connectorContext(QVariantMap context)
{
    if (context.isEmpty()) return {};
    auto screens = context.value("screens").toList();
    for (auto &value : screens) {
        auto row = value.toMap();
        for (const char *field : {"manufacturer", "model", "serialNumber"}) row.remove(QLatin1String(field));
        value = row;
    }
    context.insert("screens", screens);
    return context;
}

QString primaryName(const QObject *workspace)
{
    const auto screens = workspace->property("screens").toList();
    const auto order = workspace->property("screenOrder").toList();
    auto *primary = (screens.size() == 1 ? screens.first() : order.value(0)).value<QObject *>();
    return primary ? primary->property("name").toString() : QString();
}

QString signature(const QVariantMap &value)
{
    if (value.isEmpty()) return {};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument::fromVariant(value).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

void connectNamed(QObject *sender, const char *name, QObject *receiver, const char *slot)
{
    if (!sender) return;
    const auto destination = receiver->metaObject()->method(receiver->metaObject()->indexOfSlot(slot));
    for (int i = 0; i < sender->metaObject()->methodCount(); ++i) {
        const auto signal = sender->metaObject()->method(i);
        if (signal.methodType() == QMetaMethod::Signal && signal.name() == name) {
            QObject::connect(sender, signal, receiver, destination, Qt::DirectConnection);
            return;
        }
    }
}
}

QString windowConfigurationScope(const QObject *workspace, bool legacy)
{
    if (!workspace) return {};
    const auto context = configuration(workspace);
    return signature(legacy ? context : connectorContext(context));
}

WindowStateScope::WindowStateScope(QObject *parent) : QObject(parent) {}

WindowStateScope *WindowStateScope::self()
{
    static auto *instance = new WindowStateScope(QCoreApplication::instance());
    return instance;
}

void WindowStateScope::retain()
{
    if (++m_users == 1) attach();
}

void WindowStateScope::release()
{
    if (--m_users) return;
    if (m_wrapper) disconnect(m_wrapper, nullptr, this, nullptr);
    if (m_workspace) disconnect(m_workspace, nullptr, this, nullptr);
    for (auto *output : m_watched) disconnect(output, nullptr, this, nullptr);
    m_watched.clear();
    m_wrapper = nullptr;
    m_workspace = nullptr;
    m_scope.clear();
    m_legacyScope.clear();
    m_connectorScope.clear();
    m_legacyContext.clear();
    m_roles.clear();
    m_origins.clear();
    m_changing = false;
}

QString WindowStateScope::current()
{
    if (m_users) attach();
    return m_scope;
}

QString WindowStateScope::legacyFor(const QString &scope, bool physical)
{
    if (scope.isEmpty() || scope != m_scope) return {};
    if (!physical) {
        if (m_connectorScope.isEmpty()) m_connectorScope = signature(connectorContext(m_legacyContext));
        return m_connectorScope;
    }
    if (m_legacyScope.isEmpty()) m_legacyScope = signature(m_legacyContext);
    return m_legacyScope;
}

void WindowStateScope::attach()
{
    auto *wrapper = windowStateWorkspace();
    if (!wrapper || wrapper == m_wrapper) return;
    m_wrapper = wrapper;
    auto *interface = QDBusConnection::sessionBus().objectRegisteredAt(QStringLiteral("/KWin"));
    m_workspace = interface ? interface->parent() : nullptr;
    // outputRemoved is emitted before KWin evacuates tiles/windows. Geometry
    // notifications precede rearrangement as well. Keep the OLD scope until
    // outputsChanged completes the transaction.
    connectNamed(m_workspace, "outputAdded", this, "changing()");
    connectNamed(m_workspace, "outputRemoved", this, "changing()");
    connectNamed(m_workspace, "outputsChanged", this, "changed()");
    connectNamed(m_wrapper, "screenOrderChanged", this, "orderChanged()");
    connectNamed(m_wrapper, "desktopLayoutChanged", this, "changing()");
    connectNamed(m_wrapper, "desktopsChanged", this, "changed()");
    changed();
}

void WindowStateScope::watchOutputs()
{
    if (!m_wrapper) return;
    for (const auto &value : m_wrapper->property("screens").toList()) {
        auto *output = value.value<QObject *>();
        if (!output || m_watched.contains(output)) continue;
        m_watched.insert(output);
        connect(output, &QObject::destroyed, this, [this, output] { m_watched.remove(output); });
        connectNamed(output, "geometryChanged", this, "changing()");
        connectNamed(output, "scaleChanged", this, "changing()");
    }
}

void WindowStateScope::orderChanged()
{
    if (m_wrapper && primaryName(m_wrapper) != nameFor("primary")) changing();
}

void WindowStateScope::changing()
{
    if (m_changing || m_scope.isEmpty()) return;
    m_changing = true;
    snapshotWindowStates(m_scope, m_origins);
    // Also handles grid/layout changes without an outputsChanged notification.
    QTimer::singleShot(0, this, &WindowStateScope::changed);
}

void WindowStateScope::changed()
{
    if (!m_wrapper) return;
    m_legacyContext = configuration(m_wrapper);
    const auto previousScope = m_scope;
    m_legacyScope.clear();
    m_connectorScope.clear();
    m_roles.clear();
    m_origins.clear();
    const auto primary = primaryName(m_wrapper);
    QMap<QString, QRectF> rectangles;
    for (const auto &value : m_legacyContext.value("screens").toList()) {
        const auto row = value.toMap();
        const auto name = row.value("name").toString();
        QRectF rect(row.value("x").toDouble(), row.value("y").toDouble(),
                    row.value("width").toDouble(), row.value("height").toDouble());
        if (name.isEmpty() || !rect.isValid()) continue;
        rectangles.insert(name, rect);
        m_origins.insert(name, QVariantMap{{"x", rect.x()}, {"y", rect.y()},
                                         {"width", rect.width()}, {"height", rect.height()}});
    }
    if (rectangles.contains(primary)) {
        m_roles.insert(primary, "primary");
        const auto center = rectangles.take(primary).center();
        // Sort by distance, then by the center coordinates for symmetric layouts.
        QMap<QString, QMap<std::tuple<double, double, double>, QStringList>> sides;
        for (auto it = rectangles.cbegin(); it != rectangles.cend(); ++it) {
            const auto delta = it.value().center() - center;
            const double x = delta.x(), y = delta.y();
            if (x == 0 && y == 0) continue;
            const QString side = std::abs(x) >= std::abs(y) ? (x < 0 ? "left" : "right") : (y < 0 ? "top" : "bottom");
            sides[side][{x*x + y*y, x, y}].append(it.key());
        }
        for (auto side = sides.cbegin(); side != sides.cend(); ++side) {
            int rank = 1;
            for (const auto &names : side.value()) {
                if (names.size() == 1) m_roles.insert(names.first(), side.key() + "-" + QString::number(rank));
                rank += names.size();
            }
        }
    }
    // Only a runtime invalidation token. No topology hash is persisted in v4.
    m_scope = m_roles.isEmpty() ? QString() : signature({{"screens", m_origins}, {"primary", primary}});
    m_changing = false;
    watchOutputs();
    if (m_scope != previousScope) Q_EMIT scopeChanged(m_scope);
}
}
