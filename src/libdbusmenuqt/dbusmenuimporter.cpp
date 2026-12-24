/* This file is part of the dbusmenu-qt library
    SPDX-FileCopyrightText: 2009 Canonical
    SPDX-FileContributor: Aurelien Gateau <aurelien.gateau@canonical.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/
#include "dbusmenuimporter.h"

#include "debug.h"

// STL
#include <utility>
#include <functional>

// Qt
#include <QSharedPointer>

// Qt
#include <QActionGroup>
#include <QApplication>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDebug>
#include <QFont>
#include <QMenu>
#include <QKeyEvent>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>

// Local
#include "dbusmenushortcut_p.h"
#include "dbusmenutypes_p.h"
#include "utils_p.h"

// Generated
#include "dbusmenu_interface.h"

static constexpr auto DBUSMENU_PROPERTY_ID = "_dbusmenu_id";
static constexpr auto DBUSMENU_PROPERTY_ROOT_ID = "_dbusmenu_root_id";
static constexpr auto DBUSMENU_PROPERTY_LABEL = "_dbusmenu_label";
static constexpr auto DBUSMENU_PROPERTY_ICON_NAME = "_dbusmenu_icon_name";
static constexpr auto DBUSMENU_PROPERTY_ICON_DATA_HASH = "_dbusmenu_icon_data_hash";
static constexpr auto DBUSMENU_PROPERTY_GENERATION = "_dbusmenu_layout_generation";
static constexpr auto DBUSMENU_PROPERTY_MENU = "_dbusmenu_request_menu";
static constexpr auto DBUSMENU_PROPERTY_PENDING = "_dbusmenu_update_pending";

static constexpr int MAX_ACTIONS_PER_MENU = 1000;
static constexpr int MAX_TOTAL_ACTIONS = DBusMenuLimits::MaxActions;

static QAction *createKdeTitle(QWidget *parent)
{
    QToolButton *titleWidget = new QToolButton(nullptr);
    QFont font = titleWidget->font();
    font.setBold(true);
    titleWidget->setFont(font);
    titleWidget->setDown(true);
    titleWidget->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    QWidgetAction *titleAction = new QWidgetAction(parent);
    titleAction->setDefaultWidget(titleWidget);
    // Keep the heading in sync without binding clicks to QAction::trigger().
    QObject::connect(titleAction, &QAction::changed, titleWidget, [titleAction, titleWidget] {
        titleWidget->setIcon(titleAction->icon());
        titleWidget->setText(titleAction->text());
    });
    return titleAction;
}

class DBusMenuImporterPrivate
{
public:
    DBusMenuImporter *q;

    DBusMenuInterface *m_interface = nullptr;
    QMenu *m_menu = nullptr;
    using ActionForId = QHash<int, QAction *>;
    ActionForId m_actionForId;
    QTimer m_pendingLayoutUpdateTimer;

    QSet<int> m_pendingLayoutUpdates;
    QPointer<QObject> m_activationRequest;

    void finishActivationRequest(QObject *request)
    {
        if (!request) {
            return;
        }

        // A completed request may remain alive until DeferredDelete is
        // processed. Disconnect it immediately so it cannot handle later
        // menu updates during that interval.
        QObject::disconnect(q, nullptr, request, nullptr);

        if (m_activationRequest == request) {
            m_activationRequest.clear();
        }
        request->deleteLater();
    }

    void cancelActivationRequest()
    {
        const QPointer<QObject> request = m_activationRequest;
        m_activationRequest.clear();
        delete request.data();
    }

    void stampRequest(QDBusPendingCallWatcher *watcher, QMenu *menu)
    {
        const quint64 generation = menu->property(DBUSMENU_PROPERTY_GENERATION).toULongLong() + 1;
        menu->setProperty(DBUSMENU_PROPERTY_GENERATION, generation);
        watcher->setProperty(DBUSMENU_PROPERTY_GENERATION, generation);
        watcher->setProperty(DBUSMENU_PROPERTY_MENU, QVariant::fromValue(QPointer<QMenu>(menu)));
    }

    QMenu *menuForRequest(QDBusPendingCallWatcher *watcher) const
    {
        const auto menu = watcher->property(DBUSMENU_PROPERTY_MENU).value<QPointer<QMenu>>();
        if (!menu || menuForId(watcher->property(DBUSMENU_PROPERTY_ID).toInt()) != menu
            || menu->property(DBUSMENU_PROPERTY_GENERATION) != watcher->property(DBUSMENU_PROPERTY_GENERATION)) {
            return nullptr;
        }
        return menu;
    }

    QDBusPendingCallWatcher *refresh(int id)
    {
        QMenu *menu = menuForId(id);
        if (!menu) return nullptr;
        const auto call = m_interface->GetLayout(id, 1, QStringList());
        QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(call, q);
        watcher->setProperty(DBUSMENU_PROPERTY_ID, id);
        stampRequest(watcher, menu);
        QObject::connect(watcher, &QDBusPendingCallWatcher::finished, q, &DBusMenuImporter::slotGetLayoutFinished);

        return watcher;
    }

    QMenu *createMenu(QWidget *parent)
    {
        QMenu *menu = q->createMenu(parent);
        QObject::connect(menu, &QMenu::hovered, q, &DBusMenuImporter::slotActionHovered);
        return menu;
    }

    // Initialize the action's structure before applying mutable properties.
    QAction *createAction(int id, const QVariantMap &_map, QWidget *parent)
    {
        QVariantMap map = _map;
        const bool isKdeTitle = map.take(QStringLiteral("x-kde-title")).toBool();
        QAction *action = isKdeTitle ? createKdeTitle(parent) : new QAction(parent);
        action->setProperty(DBUSMENU_PROPERTY_ID, id);

        const QString type = map.take(QStringLiteral("type")).toString();
        if (type == QLatin1StringView("separator")) {
            action->setSeparator(true);
        }

        if (map.take(QStringLiteral("children-display")).toString() == QLatin1StringView("submenu")) {
            QMenu *menu = createMenu(parent);
            action->setMenu(menu);
        }

        const QString toggleType = map.take(QStringLiteral("toggle-type")).toString();
        if (!toggleType.isEmpty()) {
            action->setCheckable(true);
            if (toggleType == QLatin1StringView("radio")) {
                QActionGroup *group = new QActionGroup(action);
                group->addAction(action);
            }
        }

        updateAction(action, map);

        return action;
    }

    // Retired widgets may live until deferred deletion, but their IDs must
    // stop resolving immediately, including those of owned descendants.
    void forgetAction(QAction *action)
    {
        QList<QAction *> pending{action};
        while (!pending.isEmpty()) {
            QAction *current = pending.takeLast();
            if (QMenu *subMenu = current->menu()) {
                for (QAction *child : subMenu->actions()) {
                    if (child->parent() == subMenu) pending.append(child);
                }
            }
            const int id = current->property(DBUSMENU_PROPERTY_ID).toInt();
            auto it = m_actionForId.find(id);
            if (it != m_actionForId.end() && it.value() == current) {
                m_actionForId.erase(it);
            }
        }
    }

    /**
     * Apply a complete layout's mutable properties, including omitted defaults.
     *
     * @param action the action to update
     * @param map holds the property values
     */
    void updateAction(QAction *action, const QVariantMap &map)
    {
        for (const auto key : {"label", "enabled", "visible", "toggle-state", "shortcut"}) {
            const QString property = QLatin1StringView(key);
            updateActionProperty(action, property, map.value(property));
        }

        // Select the icon source before updating it: clearing an absent source
        // must not erase the icon supplied by the other source.
        const QVariant iconName = map.value(QStringLiteral("icon-name"));
        if (!iconName.toString().isEmpty()) {
            updateActionIconByName(action, iconName);
        } else {
            const QVariant iconData = map.value(QStringLiteral("icon-data"));
            if (iconData.toByteArray().isEmpty()) {
                action->setProperty(DBUSMENU_PROPERTY_ICON_NAME, QVariant());
                action->setProperty(DBUSMENU_PROPERTY_ICON_DATA_HASH, QVariant());
                action->setIcon(QIcon());
            } else {
                updateActionIconByData(action, iconData);
            }
        }
    }

    void updateActionProperty(QAction *action, const QString &key, const QVariant &value)
    {
        if (key == QLatin1StringView("label")) {
            updateActionLabel(action, value);
        } else if (key == QLatin1StringView("enabled")) {
            action->setEnabled(value.isValid() ? value.toBool() : true);
        } else if (key == QLatin1StringView("toggle-state")) {
            if (action->isCheckable()) {
                action->setChecked(value.toInt() == 1);
            }
        } else if (key == QLatin1StringView("icon-name")) {
            updateActionIconByName(action, value);
        } else if (key == QLatin1StringView("icon-data")) {
            updateActionIconByData(action, value);
        } else if (key == QLatin1StringView("visible")) {
            action->setVisible(value.isValid() ? value.toBool() : true);
        } else if (key == QLatin1StringView("shortcut")) {
            updateActionShortcut(action, value);
        }
    }

    void updateActionLabel(QAction *action, const QVariant &value)
    {
        action->setProperty(DBUSMENU_PROPERTY_LABEL, value.toString());
        QString text = menuLabelToQt(value.toString());
        if (action->menu()) {
            text += QLatin1StringView("  ");
        }
        action->setText(text);
    }

    void updateActionIconByName(QAction *action, const QVariant &value)
    {
        const QString iconName = value.toString();
        const QString previous = action->property(DBUSMENU_PROPERTY_ICON_NAME).toString();
        if (previous == iconName) {
            return;
        }
        action->setProperty(DBUSMENU_PROPERTY_ICON_DATA_HASH, QVariant());
        action->setProperty(DBUSMENU_PROPERTY_ICON_NAME, iconName);
        if (iconName.isEmpty()) {
            action->setIcon(QIcon());
            return;
        }
        action->setIcon(q->iconForName(iconName));
    }

    void updateActionIconByData(QAction *action, const QVariant &value)
    {
        const QByteArray data = value.toByteArray();
        uint dataHash = qHash(data);
        uint previousDataHash = action->property(DBUSMENU_PROPERTY_ICON_DATA_HASH).toUInt();
        if (previousDataHash == dataHash) {
            return;
        }
        action->setProperty(DBUSMENU_PROPERTY_ICON_NAME, QVariant());
        action->setProperty(DBUSMENU_PROPERTY_ICON_DATA_HASH, dataHash);
        QPixmap pix;
        if (!pix.loadFromData(data)) {
            action->setIcon(QIcon());
            return;
        }
        action->setIcon(QIcon(pix));
    }

    void updateActionShortcut(QAction *action, const QVariant &value)
    {
        if (!value.isValid()) {
            action->setShortcut(QKeySequence());
            return;
        }
        QDBusArgument arg = value.value<QDBusArgument>();
        DBusMenuShortcut dmShortcut;
        arg >> dmShortcut;
        QKeySequence keySequence = dmShortcut.toKeySequence();
        action->setShortcut(keySequence);
    }

    QMenu *menuForId(int id) const
    {
        if (id == 0) {
            return q->menu();
        }
        QAction *action = m_actionForId.value(id);
        if (!action) {
            return nullptr;
        }
        return action->menu();
    }

    void slotItemsPropertiesUpdated(const DBusMenuItemList &updatedList, const DBusMenuItemKeysList &removedList);

    void sendEvent(int id, const QString &eventId)
    {
        m_interface->Event(id, eventId, QDBusVariant(QString()), 0u);
    }
};

DBusMenuImporter::DBusMenuImporter(const QString &service, const QString &path, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<DBusMenuImporterPrivate>())
{
    DBusMenuTypes_register();

    d->q = this;
    d->m_interface = new DBusMenuInterface(service, path, QDBusConnection::sessionBus(), this);

    d->m_pendingLayoutUpdateTimer.setSingleShot(true);
    connect(&d->m_pendingLayoutUpdateTimer, &QTimer::timeout, this, &DBusMenuImporter::processPendingLayoutUpdates);

    connect(d->m_interface, &DBusMenuInterface::LayoutUpdated, this, &DBusMenuImporter::slotLayoutUpdated);
    connect(d->m_interface, &DBusMenuInterface::ItemActivationRequested, this, &DBusMenuImporter::slotItemActivationRequested);
    connect(d->m_interface, &DBusMenuInterface::ItemsPropertiesUpdated, this, [this](const DBusMenuItemList &updatedList, const DBusMenuItemKeysList &removedList) {
        d->slotItemsPropertiesUpdated(updatedList, removedList);
    });

    // Creating the root menu can call a derived importer's createMenu().
    QMetaObject::invokeMethod(this, [this] { d->refresh(0); }, Qt::QueuedConnection);
}

DBusMenuImporter::~DBusMenuImporter()
{
    // Do not use "delete d->m_menu": even if we are being deleted we should
    // leave enough time for the menu to finish what it was doing, for example
    // if it was being displayed.
    if (d->m_menu) {
        // The root is created lazily and may not have been requested yet.
        d->m_menu->deleteLater();
    }
}

void DBusMenuImporter::slotLayoutUpdated(uint revision, int parentId)
{
    Q_UNUSED(revision)
    QSet<int> ids{parentId};
    QSet<int> loadedMenus;
    if (d->m_menu && d->m_menu->property(DBUSMENU_PROPERTY_ROOT_ID).isValid()) loadedMenus.insert(0);
    // Referenced GMenu roots are not actions; resolve them through live menus.
    for (auto it = d->m_actionForId.cbegin(); it != d->m_actionForId.cend(); ++it) {
        QMenu *menu = it.value()->menu();
        if (!menu || !menu->property(DBUSMENU_PROPERTY_ROOT_ID).isValid()) continue;
        loadedMenus.insert(it.key());
        if (menu->property(DBUSMENU_PROPERTY_ROOT_ID) == QVariant(parentId)) {
            ids.insert(it.key());
        }
    }
    // Flattened GMenu sections have no corresponding action or returned root.
    if (ids.size() == 1 && !d->menuForId(parentId)) ids.unite(loadedMenus);
    for (int id : std::as_const(ids)) {
        if (QMenu *menu = d->menuForId(id)) {
            menu->setProperty(DBUSMENU_PROPERTY_GENERATION, menu->property(DBUSMENU_PROPERTY_GENERATION).toULongLong() + 1);
            menu->setProperty(DBUSMENU_PROPERTY_PENDING, false);
        }
    }
    d->m_pendingLayoutUpdates.unite(ids);
    if (!d->m_pendingLayoutUpdateTimer.isActive()) {
        d->m_pendingLayoutUpdateTimer.start();
    }
}

void DBusMenuImporter::processPendingLayoutUpdates()
{
    QSet<int> ids;
    ids.swap(d->m_pendingLayoutUpdates);
    for (int id : std::as_const(ids)) {
        d->refresh(id);
    }
}

QMenu *DBusMenuImporter::menu() const
{
    if (!d->m_menu) {
        d->m_menu = d->createMenu(nullptr);
    }
    return d->m_menu;
}

void DBusMenuImporterPrivate::slotItemsPropertiesUpdated(const DBusMenuItemList &updatedList, const DBusMenuItemKeysList &removedList)
{
    bool needLayoutUpdate = false;
    for (const DBusMenuItem &item : updatedList) {
        QAction *action = m_actionForId.value(item.id);
        if (!action) {
            // We don't know this action. It probably is in a menu we haven't fetched yet.
            // This can happen if a new item is added but LayoutUpdated hasn't been received yet.
            needLayoutUpdate = true;
            continue;
        }

        auto it = item.properties.constBegin();
        const auto end = item.properties.constEnd();
        for (; it != end; ++it) {
            updateActionProperty(action, it.key(), it.value());
        }
    }

    for (const DBusMenuItemKeys &item : removedList) {
        QAction *action = m_actionForId.value(item.id);
        if (!action) {
            // We don't know this action. It probably is in a menu we haven't fetched yet.
            needLayoutUpdate = true;
            continue;
        }

        for (const QString &key : item.properties) {
            updateActionProperty(action, key, QVariant());
        }
    }

    if (needLayoutUpdate) {
        q->slotLayoutUpdated(0, 0);
    }
}

QAction *DBusMenuImporter::actionForId(int id) const
{
    return d->m_actionForId.value(id);
}

void DBusMenuImporter::slotItemActivationRequested(int id, uint /*timestamp*/)
{
    cancelActivationRequest();
    QAction *action = d->m_actionForId.value(id);
    if (action) {
        Q_EMIT actionActivationRequested(action);
        return;
    }

    // The protocol has no parent lookup. Fetch only the ID tree on an explicit
    // request for an unknown item, then import the menus along its path.
    auto *request = new QObject(this);
    d->m_activationRequest = request;
    QTimer::singleShot(5000, request, &QObject::deleteLater);
    auto *watcher = new QDBusPendingCallWatcher(d->m_interface->GetLayout(0, -1, {QStringLiteral("children-display")}), request);
    connect(watcher, &QDBusPendingCallWatcher::finished, request, [this, request, id](QDBusPendingCallWatcher *finished) {
        const QDBusPendingReply<uint, DBusMenuLayoutItem> reply = *finished;
        finished->deleteLater();
        if (reply.isError()) { d->finishActivationRequest(request); return; }
        QList<int> path;
        int remaining = MAX_TOTAL_ACTIONS;
        std::function<bool(const DBusMenuLayoutItem &, int)> find = [&](const DBusMenuLayoutItem &item, int depth) {
            if (--remaining < 0 || depth > 64) return false;
            path.append(item.id);
            if (item.id == id) return true;
            for (const auto &child : item.children) {
                if (remaining <= 0) break;
                if (find(child, depth + 1)) return true;
            }
            path.removeLast();
            return false;
        };
        const auto rootItem = reply.argumentAt<1>();
        if (rootItem.truncated || !find(rootItem, 0)) { d->finishActivationRequest(request); return; }

        // Each update imports one level, keeping unrelated branches unloaded.
        struct ActivationState {
            QPointer<QMenu> waiting;
            QSet<int> requested;
        };
        const auto state = QSharedPointer<ActivationState>::create();
        auto advance = [this, request, path, id, state](QMenu *updated) {
            if (d->m_activationRequest != request) return;
            if (state->waiting && state->waiting != updated) return;
            state->waiting.clear();
            for (qsizetype i = 0; i < path.size(); ++i) {
                if (path.at(i) == 0) continue;
                QAction *item = d->m_actionForId.value(path.at(i));
                if (item) continue;
                QMenu *parent = i > 0 ? d->menuForId(path.at(i - 1)) : nullptr;
                const int parentId = i > 0 ? path.at(i - 1) : 0;
                if (!parent || state->requested.contains(parentId)) { d->finishActivationRequest(request); return; }
                state->requested.insert(parentId);
                state->waiting = parent;
                updateMenu(parent);
                return;
            }
            QAction *target = d->m_actionForId.value(id);
            d->finishActivationRequest(request);
            if (target) Q_EMIT actionActivationRequested(target);
        };
        const QPointer<QObject> lifetime(request);
        if (lifetime) {
            connect(this, &DBusMenuImporter::menuUpdated, lifetime, advance);
        }
        advance(nullptr);
    });
}

void DBusMenuImporter::cancelActivationRequest()
{
    d->cancelActivationRequest();
}

void DBusMenuImporter::slotGetLayoutFinished(QDBusPendingCallWatcher *watcher)
{
    const int parentId = watcher->property(DBUSMENU_PROPERTY_ID).toInt();
    watcher->deleteLater();

    QMenu *menu = d->menuForRequest(watcher);
    if (!menu) return;
    menu->setProperty(DBUSMENU_PROPERTY_PENDING, false);

    const QDBusPendingReply<uint, DBusMenuLayoutItem> reply = *watcher;
    if (!reply.isValid()) {
        qCWarning(DBUSMENUQT) << reply.error().message();
        Q_EMIT menuUpdated(menu);
        return;
    }

    const DBusMenuLayoutItem rootItem = reply.argumentAt<1>();

    if (rootItem.truncated) {
        qCWarning(DBUSMENUQT) << "Ignoring menu layout exceeding" << MAX_TOTAL_ACTIONS << "actions for" << parentId;
        Q_EMIT menuUpdated(menu);
        return;
    }

    if (parentId == 0 && rootItem.id != 0) {
        qCWarning(DBUSMENUQT) << "Ignoring root menu layout with nonzero root ID" << rootItem.id;
        Q_EMIT menuUpdated(menu);
        return;
    }

    // The request identifies the target menu. KDE's GMenu proxy may return
    // the referenced submenu's root ID instead of the requested entry's ID.

    int childCount = rootItem.children.count();
    if (childCount > MAX_ACTIONS_PER_MENU) {
        qCWarning(DBUSMENUQT) << "Menu children count" << childCount << "exceeds limit" << MAX_ACTIONS_PER_MENU << ". Truncating.";
        childCount = MAX_ACTIONS_PER_MENU;
    }

    QSet<int> newIds;
    newIds.reserve(childCount);
    for (int i = 0; i < childCount; ++i) {
        const int id = rootItem.children.at(i).id;
        QAction *existing = d->m_actionForId.value(id);
        QMenu *subMenu = existing ? existing->menu() : nullptr;
        bool createsCycle = false;
        // A direct child cannot be an ancestor of its own parent.
        if (subMenu && subMenu->parentWidget() != menu) {
            // QMenu popups are windows: follow ownership across window boundaries.
            for (QWidget *ancestor = menu; ancestor; ancestor = ancestor->parentWidget()) {
                if (ancestor == subMenu) {
                    createsCycle = true;
                    break;
                }
            }
        }
        if (newIds.contains(id) || id == 0 || id == parentId || id == rootItem.id || createsCycle) {
            qCWarning(DBUSMENUQT) << "Ignoring invalid menu layout for" << parentId << "with child ID" << id;
            Q_EMIT menuUpdated(menu);
            return;
        }
        newIds.insert(id);
    }

    menu->setProperty(DBUSMENU_PROPERTY_ROOT_ID, rootItem.id);
    menu->setUpdatesEnabled(false);

    const auto actionIdentity = [](const QAction *action) {
        // Compare exported labels: KDE may have added mnemonic markers locally.
        return QVariantList{action->property(DBUSMENU_PROPERTY_LABEL),
                            action->property(DBUSMENU_PROPERTY_ICON_NAME),
                            action->property(DBUSMENU_PROPERTY_ICON_DATA_HASH),
                            action->shortcut().toString(QKeySequence::PortableText),
                            action->isCheckable(), bool(action->menu())};
    };
    const QPointer<QAction> selectedAction(menu->activeAction());
    const QVariantList selectedIdentity = selectedAction ? actionIdentity(selectedAction) : QVariantList();

    const auto actions = menu->actions();
    // 1. Remove actions no longer present and keep valid ones in currentActions
    QList<QAction *> currentActions;
    currentActions.reserve(actions.count());
    for (QAction *action : std::as_const(actions)) {
        const int id = action->property(DBUSMENU_PROPERTY_ID).toInt();
        if (!newIds.contains(id)) {
            menu->removeAction(action);
            if (action->parent() == menu) {
                d->forgetAction(action);
                if (QMenu *subMenu = action->menu()) {
                    subMenu->deleteLater();
                }
                action->deleteLater();
            }
        } else {
            currentActions.append(action);
        }
    }

    // 2. Synchronize existing actions and add new ones
    QList<QAction *> finalActions;
    finalActions.reserve(childCount);
    QSet<QAction *> usedActions;
    usedActions.reserve(currentActions.count());

    int nextUnusedIndex = 0;
    int ignoredCount = 0;
    for (int i = 0; i < childCount; ++i) {
        const DBusMenuLayoutItem &dbusMenuItem = rootItem.children.at(i);
        QAction *action = d->m_actionForId.value(dbusMenuItem.id);
        const bool isExistingAction = action != nullptr;

        if (action) {
            if (action->parent() != menu) {
                // Detach before the old parent's next layout can delete the action.
                if (auto *previousMenu = qobject_cast<QMenu *>(action->parent())) {
                    previousMenu->removeAction(action);
                }
                action->setParent(menu);
                if (QMenu *subMenu = action->menu()) {
                    subMenu->setParent(menu, subMenu->windowFlags());
                }
            }
        } else {
            // Create
            if (d->m_actionForId.count() >= MAX_TOTAL_ACTIONS) {
                ignoredCount++;
                continue;
            }
            const int id = dbusMenuItem.id;
            action = d->createAction(id, dbusMenuItem.properties, menu);
            d->m_actionForId.insert(id, action);

            connect(action, &QObject::destroyed, this, [this, id](QObject *destroyedAction) {
                // A later layout can reuse the ID before deleteLater() runs.
                // Do not remove the replacement when the old action is destroyed.
                auto it = d->m_actionForId.find(id);
                if (it != d->m_actionForId.end() && it.value() == destroyedAction) {
                    d->m_actionForId.erase(it);
                }
            });

            connect(action, &QAction::triggered, this, [id, this]() {
                sendClickedEvent(id);
            });

            if (QMenu *menuAction = action->menu()) {
                connect(menuAction, &QMenu::aboutToShow, this, &DBusMenuImporter::slotMenuAboutToShow, Qt::UniqueConnection);
            }
        }

        // Find the first unused action in currentActions to be the "before" action.
        while (nextUnusedIndex < currentActions.count() && usedActions.contains(currentActions.at(nextUnusedIndex))) {
            nextUnusedIndex++;
        }
        QAction *before = (nextUnusedIndex < currentActions.count()) ? currentActions.at(nextUnusedIndex) : nullptr;

        if (before != action) {
            menu->insertAction(before, action);
        }
        if (isExistingAction) {
            d->updateAction(action, dbusMenuItem.properties);
        }

        finalActions.append(action);
        usedActions.insert(action);
    }
    Q_ASSERT(menu->actions() == finalActions);

    // Some applications rebuild a submenu with fresh IDs while it is opening.
    // Retain its keyboard selection only if the same command has one clear match.
    if (!selectedIdentity.isEmpty() && menu->isVisible() && !menu->activeAction()
        && !finalActions.contains(selectedAction)) {
        QAction *replacement = nullptr;
        for (QAction *action : std::as_const(finalActions)) {
            if (!action->isVisible() || !action->isEnabled() || action->isSeparator()
                || actionIdentity(action) != selectedIdentity) {
                continue;
            }
            if (replacement) {
                replacement = nullptr;
                break;
            }
            replacement = action;
        }
        if (replacement) menu->setActiveAction(replacement);
    }

    if (ignoredCount > 0) {
        qCWarning(DBUSMENUQT) << "Maximum total actions limit reached (" << MAX_TOTAL_ACTIONS << ")." << ignoredCount << "new actions were ignored.";
    }

    connect(menu, &QMenu::aboutToHide, this, &DBusMenuImporter::slotMenuAboutToHide, Qt::UniqueConnection);
    menu->setUpdatesEnabled(true);
    Q_EMIT menuUpdated(menu);
}

void DBusMenuImporter::sendClickedEvent(int id)
{
    d->sendEvent(id, QStringLiteral("clicked"));
}

void DBusMenuImporter::updateMenu()
{
    updateMenu(DBusMenuImporter::menu());
}

void DBusMenuImporter::updateMenu(QMenu *menu)
{
    Q_ASSERT(menu);

    QAction *action = menu->menuAction();
    if (!action) {
        return;
    }

    const int id = action->property(DBUSMENU_PROPERTY_ID).toInt();

    if (menu->property(DBUSMENU_PROPERTY_PENDING).toBool()) {
        return; // Update already in progress, ignore re-entrant call.
    }
    menu->setProperty(DBUSMENU_PROPERTY_PENDING, true);

    const auto call = d->m_interface->AboutToShow(id);
    QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(call, this);
    watcher->setProperty(DBUSMENU_PROPERTY_ID, id);
    d->stampRequest(watcher, menu);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, &DBusMenuImporter::slotAboutToShowDBusCallFinished);

    // Firefox deliberately ignores "aboutToShow" whereas Qt ignores" opened", so we'll just send both all the time...
    d->sendEvent(id, QStringLiteral("opened"));
}

void DBusMenuImporter::slotAboutToShowDBusCallFinished(QDBusPendingCallWatcher *watcher)
{
    const int id = watcher->property(DBUSMENU_PROPERTY_ID).toInt();
    watcher->deleteLater();

    QMenu *menu = d->menuForRequest(watcher);
    if (!menu) return;

    const QDBusPendingReply<bool> reply = *watcher;
    if (reply.isError()) {
        qCWarning(DBUSMENUQT) << "Call to AboutToShow() failed:" << reply.error().message();
    }
    // Always fetch the layout: exporters may miss updates or not implement
    // AboutToShow, and this activation may have superseded an earlier refresh.
    d->refresh(id);
}

void DBusMenuImporter::slotMenuAboutToHide()
{
    QMenu *menu = qobject_cast<QMenu *>(sender());
    Q_ASSERT(menu);

    QAction *action = menu->menuAction();
    Q_ASSERT(action);

    const int id = action->property(DBUSMENU_PROPERTY_ID).toInt();
    d->sendEvent(id, QStringLiteral("closed"));
}

void DBusMenuImporter::slotMenuAboutToShow()
{
    QMenu *menu = qobject_cast<QMenu *>(sender());
    Q_ASSERT(menu);

    retryEmptySubMenu(menu);
    updateMenu(menu);
}

void DBusMenuImporter::retryEmptySubMenu(QMenu *menu)
{
    auto *parent = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    QAction *action = parent ? parent->activeAction() : nullptr;
    if (!menu->actions().isEmpty() || !action || action->menu() != menu || parent == menu) {
        return;
    }

    // QMenu cannot open an empty submenu while its D-Bus contents are in flight.
    auto *request = new QObject(this);
    const QPointer<QMenu> parentMenu(parent);
    const QPointer<QAction> requestedAction(action);
    const QPointer<QMenu> requestedMenu(menu);
    connect(parent, &QMenu::aboutToHide, request, [request] { request->setProperty("cancelled", true); });
    connect(parent, &QMenu::hovered, request, [request, requestedAction](QAction *hovered) {
        if (hovered != requestedAction) request->setProperty("cancelled", true);
    });
    connect(this, &DBusMenuImporter::menuUpdated, request, [request, parentMenu, requestedAction, requestedMenu](QMenu *updated) {
        if (!requestedMenu || updated != requestedMenu) return;
        QTimer::singleShot(0, request, [request, parentMenu, requestedAction, requestedMenu] {
            const QPointer<QObject> guard(request);
            if (!request->property("cancelled").toBool() && parentMenu && requestedAction
                && parentMenu->isVisible() && parentMenu->activeAction() == requestedAction
                && QApplication::activePopupWidget() == parentMenu && requestedMenu
                && requestedAction->menu() == requestedMenu
                && !requestedMenu->isVisible() && !requestedMenu->actions().isEmpty()) {
                const auto key = parentMenu->layoutDirection() == Qt::RightToLeft ? Qt::Key_Left : Qt::Key_Right;
                QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
                QCoreApplication::sendEvent(parentMenu, &event);
            }
            if (guard) guard->deleteLater();
        });
    });
    QTimer::singleShot(5000, request, &QObject::deleteLater);
}

void DBusMenuImporter::slotActionHovered(QAction *action)
{
    if (action && action->menu() && action->menu()->actions().isEmpty()) {
        updateMenu(action->menu());
    }
}

QMenu *DBusMenuImporter::createMenu(QWidget *parent)
{
    return new QMenu(parent);
}

QIcon DBusMenuImporter::iconForName(const QString &name)
{
    return QIcon::fromTheme(name);
}

#include "moc_dbusmenuimporter.cpp"
