/*
 * Copyright (C) 2025 Guido Iodice <guido[dot]iodice[at]gmail[dot]com>
 * Copyright (C) 2020 Chris Holland <zrenfire@gmail.com>
 * Copyright (C) 2016 Kai Uwe Broulik <kde@privat.broulik.de>
 * Copyright (C) 2014 by Hugo Pereira Da Costa <hugo.pereira@free.fr>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// own
#include "AppMenuButtonGroup.h"
#include "AppMenuSearch.h"
#include "Material.h"
#include "BuildConfig.h"
#include "AppMenuModel.h"
#include "Decoration.h"
#include "NavigableMenu.h"
#include "TextButton.h"
#include "MenuOverflowButton.h"
#include "SearchButton.h"

// KDecoration
#include <KDecoration3/DecoratedWindow>

// KF
#include <KWindowSystem>
#include <KLocalizedString>

// Qt
#include <QAction>
#include <QApplication>
#include <QDebug>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScopedValueRollback>
#include <QSet>
#include <QStyle>
#include <QStyleOption>
#include <QTimer>
#include <QVariantAnimation>
#include <QWidgetAction>

#include <functional>
#include <utility>

namespace Material
{

AppMenuButtonGroup::AppMenuButtonGroup(Decoration *decoration)
    : KDecoration3::DecorationButtonGroup(decoration)
    , m_appMenuModel(new AppMenuModel(decoration, this))
    , m_currentIndex(-1)
    , m_overflowIndex(-1)
    , m_searchIndex(-1)
    , m_overflowing(false)
    , m_hamburgerMenu(false)
    , m_hovered(false)
    , m_showing(true)
    , m_alwaysShow(true)
    , m_animationEnabled(false)
    , m_animation(new QVariantAnimation(this))
    , m_opacity(1)
    , m_visibleWidth(0)
    , m_searchMenu(nullptr)
    , m_searchLineEdit(nullptr)
    , m_searchDebounceTimer(nullptr)
    , m_searchUiVisible(false)
    , m_search(new AppMenuSearch(m_appMenuModel, this))
{
    m_searchDebounceTimer = new QTimer(this);
    m_searchDebounceTimer->setInterval(150);
    m_searchDebounceTimer->setSingleShot(true);
    connect(m_searchDebounceTimer, &QTimer::timeout, this, &AppMenuButtonGroup::onSearchTimerTimeout);

    m_menuUpdateDebounceTimer = new QTimer(this);
    m_menuUpdateDebounceTimer->setInterval(100);
    m_menuUpdateDebounceTimer->setSingleShot(true);
    connect(m_menuUpdateDebounceTimer, &QTimer::timeout, this, &AppMenuButtonGroup::onMenuUpdateThrottleTimeout);

    m_delayedCacheTimer = new QTimer(this);
    m_delayedCacheTimer->setInterval(200);
    m_delayedCacheTimer->setSingleShot(true);
    connect(m_delayedCacheTimer, &QTimer::timeout, this, &AppMenuButtonGroup::onDelayedCacheTimerTimeout);

    m_resetTimer = new QTimer(this);
    m_resetTimer->setInterval(250);
    m_resetTimer->setSingleShot(true);
    connect(m_resetTimer, &QTimer::timeout, this, [this]() {
        resetButtons();
        m_menuLoadedOnce = true;
        Q_EMIT menuUpdated();
    });

    m_menuLoadFallbackTimer = new QTimer(this);
    m_menuLoadFallbackTimer->setInterval(0);
    m_menuLoadFallbackTimer->setSingleShot(true);
    connect(m_menuLoadFallbackTimer, &QTimer::timeout, this, [this]() {
        if (!m_menuLoadedOnce) {
            m_menuLoadedOnce = true;
            Q_EMIT menuUpdated();
        }
    });

    // Assign showing and opacity before we bind the onShowingChanged animation
    // so that new windows do not animate.
    setAlwaysShow(decoration->menuAlwaysShow());
    updateShowing();
    setOpacity(m_showing ? 1 : 0);

    connect(this, &AppMenuButtonGroup::showingChanged,
            this, &AppMenuButtonGroup::onShowingChanged);
    connect(this, &AppMenuButtonGroup::hoveredChanged,
            this, &AppMenuButtonGroup::updateShowing);
    connect(this, &AppMenuButtonGroup::alwaysShowChanged,
            this, &AppMenuButtonGroup::updateShowing);
    connect(this, &AppMenuButtonGroup::currentIndexChanged,
            this, &AppMenuButtonGroup::updateShowing);

    m_animationEnabled = decoration->animationsEnabled();
    m_animation->setDuration(decoration->animationsDuration());
    m_animation->setStartValue(0.0);
    m_animation->setEndValue(1.0);
    m_animation->setEasingCurve(QEasingCurve::InOutCubic);
    connect(m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        setOpacity(value.toReal());
    });

    auto decoratedClient = decoration->window();
    connect(decoratedClient, &KDecoration3::DecoratedWindow::hasApplicationMenuChanged,
            this, &AppMenuButtonGroup::onHasApplicationMenuChanged);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::applicationMenuChanged,
            this, &AppMenuButtonGroup::onApplicationMenuChanged);

    connect(this, &AppMenuButtonGroup::requestActivateOverflow,
            this, &AppMenuButtonGroup::triggerOverflow);


    connect(m_appMenuModel, &AppMenuModel::modelReset,
        this, &AppMenuButtonGroup::updateAppMenuModel);
    connect(m_appMenuModel, &AppMenuModel::menuReadyForSearch,
        this, &AppMenuButtonGroup::onMenuReadyForSearch);
    connect(m_appMenuModel, &AppMenuModel::subMenuReady,
        this, &AppMenuButtonGroup::onSubMenuReady);
    connect(m_appMenuModel, &AppMenuModel::actionActivationRequested,
        this, &AppMenuButtonGroup::activateMenuAction);

    if (decoratedClient->hasApplicationMenu()) {
        onHasApplicationMenuChanged(true);
    } else {
        // Wait the next loop if not modal.
        if (decoratedClient->isModal()) {
            m_menuLoadedOnce = true;
        } else {
            m_menuLoadFallbackTimer->start();
        }
    }
}

AppMenuButtonGroup::~AppMenuButtonGroup()
{
    if (m_searchMenu) {
        m_searchMenu->deleteLater();
    }

    // explicit destruction even
    // if it already is Qt::WA_DeleteOnClose,
    // deal whit the corner-case in which the window
    // is closed while the m_overflowMenu is open
    if (m_overflowMenu) {
        m_overflowMenu->deleteLater();
    }
}

void AppMenuButtonGroup::setupSearchMenu()
{
    m_searchMenu = qobject_cast<Decoration *>(decoration())->createNavigableMenu();
    m_searchLineEdit = new QLineEdit(m_searchMenu);
    m_searchLineEdit->setMinimumWidth(200);

    auto *searchAction = new QWidgetAction(m_searchMenu);
    m_searchMenu->ensurePolished();
    // QMenu already insets widget actions by the panel width and menu margins.
    QStyleOption option;
    option.initFrom(m_searchMenu);
    const auto metric = [&](QStyle::PixelMetric key) {
        return m_searchMenu->style()->pixelMetric(key, &option, m_searchMenu);
    };
    const int panel = metric(QStyle::PM_MenuPanelWidth);
    const auto margins = m_searchMenu->contentsMargins();
    const int horizontal = panel + metric(QStyle::PM_MenuHMargin);
    const int vertical = panel + metric(QStyle::PM_MenuVMargin);
    const auto inset = [](int space) { return space > 0 ? 0 : 3; };
    const QMargins padding(inset(horizontal + margins.left()), inset(vertical + margins.top()),
                           inset(horizontal + margins.right()), inset(vertical + margins.bottom()));
    if (padding.isNull()) {
        searchAction->setDefaultWidget(m_searchLineEdit);
    } else {
        auto *container = new QWidget(m_searchMenu);
        auto *layout = new QHBoxLayout(container);
        layout->setContentsMargins(padding);
        layout->addWidget(m_searchLineEdit);
        container->setFocusPolicy(Qt::StrongFocus);
        container->setFocusProxy(m_searchLineEdit);
        searchAction->setDefaultWidget(container);
    }
    m_searchMenu->addAction(searchAction);
    m_searchMenu->addSeparator();

    m_searchMenu->installEventFilter(this);

    connect(m_searchLineEdit, &QLineEdit::textChanged, m_searchDebounceTimer, qOverload<>(&QTimer::start));

    m_searchLineEdit->installEventFilter(this);
    m_searchLineEdit->setFocusPolicy(Qt::StrongFocus);
    m_searchLineEdit->setPlaceholderText(i18nd("plasma_applet_org.kde.plasma.appmenu","Search")+QStringLiteral("…"));
    m_searchLineEdit->setClearButtonEnabled(false);

    m_search->setSearchMenu(m_searchMenu);

    connect(m_searchMenu, &QObject::destroyed, this, [this]() {
        // QPointer clears m_searchLineEdit automatically, but stop pending
        // callbacks and reset search state when the popup disappears first.
        m_searchDebounceTimer->stop();
        m_searchUiVisible = false;
        if (m_search) {
            m_search->reset();
        }
        if (AppMenuButton *currentButton = getAppMenuButton(m_currentIndex)) {
            currentButton->setChecked(false);
        }
        setCurrentIndex(-1);
        m_hoveredButton = nullptr;
    });

    connect(m_search, &AppMenuSearch::candidatesInvalidated, this, &AppMenuButtonGroup::onMenuReadyForSearch);
    connect(m_search, &AppMenuSearch::repositionRequested, this, &AppMenuButtonGroup::repositionSearchMenu, Qt::UniqueConnection);
}

void AppMenuButtonGroup::repositionSearchMenu()
{
    if (!m_searchMenu || !m_searchMenu->isVisible()) {
        return;
    }

    auto *deco = qobject_cast<Decoration *>(decoration());
    KDecoration3::DecorationButton *button = m_searchButton;
    if (!deco || !button) {
        return;
    }

    KDecoration3::Positioner positioner;
    positioner.setAnchorRect(button->geometry());
    deco->popup(positioner, m_searchMenu);
    m_searchMenu->popup(m_searchMenu->pos()); //HACK without this the scrollbar remain even if not necessary
}

int AppMenuButtonGroup::currentIndex() const
{
    return m_currentIndex;
}

void AppMenuButtonGroup::setCurrentIndex(int set)
{
    if (m_currentIndex != set) {
        m_currentIndex = set;
        Q_EMIT currentIndexChanged();
    }
}

bool AppMenuButtonGroup::overflowing() const
{
    return m_overflowing;
}

void AppMenuButtonGroup::setOverflowing(bool set)
{
    if (m_overflowing != set) {
        m_overflowing = set;
        Q_EMIT overflowingChanged();
    }
}

bool AppMenuButtonGroup::hovered() const
{
    return m_hovered;
}

void AppMenuButtonGroup::setHovered(bool value)
{
    if (m_hovered != value) {
        m_hovered = value;
        Q_EMIT hoveredChanged(value);
    }
}

bool AppMenuButtonGroup::showing() const
{
    return m_showing;
}

void AppMenuButtonGroup::setShowing(bool value)
{
    if (m_showing != value) {
        m_showing = value;
        Q_EMIT showingChanged(value);
    }
}

bool AppMenuButtonGroup::alwaysShow() const
{
    return m_alwaysShow;
}

void AppMenuButtonGroup::setAlwaysShow(bool value)
{
    if (m_alwaysShow != value) {
        m_alwaysShow = value;
        Q_EMIT alwaysShowChanged(value);
    }
}

bool AppMenuButtonGroup::animationEnabled() const
{
    return m_animationEnabled;
}

void AppMenuButtonGroup::setAnimationEnabled(bool value)
{
    if (m_animationEnabled != value) {
        m_animationEnabled = value;
        Q_EMIT animationEnabledChanged(value);
    }
}

int AppMenuButtonGroup::animationDuration() const
{
    return m_animation->duration();
}

void AppMenuButtonGroup::setAnimationDuration(int value)
{
    if (m_animation->duration() != value) {
        m_animation->setDuration(value);
        Q_EMIT animationDurationChanged(value);
    }
}

qreal AppMenuButtonGroup::opacity() const
{
    return m_opacity;
}

void AppMenuButtonGroup::setOpacity(qreal value)
{
    if (m_opacity != value) {
        m_opacity = value;

        for (auto &tb : std::as_const(m_textButtons)) {
            if (tb) tb->setOpacity(m_opacity);
        }
        if (m_overflowButton) {
            m_overflowButton->setOpacity(m_opacity);
        }
        if (m_searchButton) {
            m_searchButton->setOpacity(m_opacity);
        }

        Q_EMIT opacityChanged(value);
    }
}

KDecoration3::DecorationButton* AppMenuButtonGroup::buttonAt(QPoint pos) const
{
    if (!geometry().contains(pos)) {
        return nullptr;
    }
    for (auto &tb : std::as_const(m_textButtons)) {
        if (tb && tb->isVisible() && tb->geometry().contains(pos)) {
            return tb;
        }
    }
    if (m_overflowButton && m_overflowButton->isVisible() && m_overflowButton->geometry().contains(pos)) {
        return m_overflowButton;
    }
    if (m_searchButton && m_searchButton->isVisible() && m_searchButton->geometry().contains(pos)) {
        return m_searchButton;
    }
    return nullptr;
}

void AppMenuButtonGroup::closeOverflowMenu()
{
    // Hiding can run synchronous callbacks. Keep the old popup separate from
    // any replacement and check whether it survived before scheduling deletion.
    const QPointer<QMenu> menu = std::exchange(m_overflowMenu, nullptr);
    if (menu) {
        menu->hide();
        if (menu) menu->deleteLater();
    }
}

void AppMenuButtonGroup::resetButtons(bool closeSearchMenu)
{
    // Structural updates preserve the open search popup; a full reset (for
    // example, when the application menu disappears) must close it.
    if (closeSearchMenu && m_searchMenu && m_searchMenu->isVisible()) {
        m_searchMenu->hide();
    }

    m_buttonIndexWaitingForPopup = -1;
    setCurrentIndex(-1);
    m_currentMenu = nullptr;
    m_searchUiVisible = false;
    m_hoveredButton = nullptr;

    if (m_searchDebounceTimer) {
        m_searchDebounceTimer->stop();
    }
    if (m_searchLineEdit) {
        m_searchLineEdit->blockSignals(true);
        m_searchLineEdit->clear();
        m_searchLineEdit->blockSignals(false);
    }
    if (m_search) {
        m_search->reset();
        m_search->invalidateCandidates();
    }

    m_textButtons.clear();
    m_overflowButton = nullptr;
    m_searchButton = nullptr;
    m_overflowIndex = -1;
    m_searchIndex = -1;

    closeOverflowMenu();

    // An empty button list must not prevent the logical state above from being reset.
    if (buttons().isEmpty()) {
        setOverflowing(false);
        m_visibleWidth = 0;
        Q_EMIT menuUpdated();
        return;
    }

    // Create a copy of the button pointers before removing them from the group.
    const auto allButtons = buttons();

    // Remove all custom buttons from the group's list, but do not delete the widgets.
    removeButton(KDecoration3::DecorationButtonType::Custom);

    // Delete the button widgets immediately to avoid layout races when recreating them.
    qDeleteAll(allButtons);

    Q_EMIT menuUpdated();
}

void AppMenuButtonGroup::onMenuReadyForSearch()
{
    if (m_search && m_searchUiVisible && m_searchLineEdit) {
        const QString currentText = m_searchLineEdit->text();
        if (!AppMenuSearch::isQueryTooShort(currentText)) {
            m_searchDebounceTimer->start();
        }
    }
}

void AppMenuButtonGroup::onHasApplicationMenuChanged(bool hasMenu)
{
    if (hasMenu) {
        m_resetTimer->stop();
        m_menuLoadedOnce = false;
        m_menuLoadFallbackTimer->start(500);
        Q_EMIT menuUpdated();

        if (m_isMenuUpdateThrottled) {
            m_pendingMenuUpdate = true;
            return;
        }
        performDebouncedMenuUpdate();
        m_isMenuUpdateThrottled = true;
        m_menuUpdateDebounceTimer->start();
    } else {
        m_menuUpdateDebounceTimer->stop();
        m_isMenuUpdateThrottled = false;
        m_pendingMenuUpdate = false;
        m_menuLoadFallbackTimer->stop();

        // Defer reset to avoid flicker during window closure
        m_resetTimer->start();
        m_menuLoadedOnce = false;
        Q_EMIT menuUpdated();
    }
}

void AppMenuButtonGroup::onApplicationMenuChanged()
{
    if (m_isMenuUpdateThrottled) {
        m_pendingMenuUpdate = true;
        return;
    }
    performDebouncedMenuUpdate();
    m_isMenuUpdateThrottled = true;
    m_menuUpdateDebounceTimer->start();
}

void AppMenuButtonGroup::onMenuUpdateThrottleTimeout()
{
    m_isMenuUpdateThrottled = false;
    if (m_pendingMenuUpdate) {
        m_pendingMenuUpdate = false;
        onApplicationMenuChanged();
    }
}

void AppMenuButtonGroup::onDelayedCacheTimerTimeout()
{
    if (!m_appMenuModel) {
        return;
    }

    if (m_buttonIndexOfMenuToCache == m_searchIndex) {
        m_appMenuModel->startDeepCaching();
    }
}

void AppMenuButtonGroup::performDebouncedMenuUpdate()
{
    auto *deco = qobject_cast<Decoration *>(decoration());
    if (!deco) {
        return;
    }
    auto decoratedClient = deco->window();
    if (m_appMenuModel && decoratedClient->hasApplicationMenu()) {
        const QString serviceName = decoratedClient->applicationMenuServiceName();
        const QString menuObjectPath = decoratedClient->applicationMenuObjectPath();
        if (!serviceName.isEmpty() && !menuObjectPath.isEmpty()) {
            m_appMenuModel->updateApplicationMenu(serviceName, menuObjectPath);
        } else {
            m_resetTimer->start();
        }
    }
}

AppMenuButtonGroup::MenuRebuildState AppMenuButtonGroup::captureMenuRebuildState() const
{
    MenuRebuildState state;
    state.searchOpen = m_currentIndex == m_searchIndex && m_searchIndex != -1;
    state.searchVisible = state.searchOpen && m_searchMenu && m_searchMenu->isVisible();
    state.overflowOpen = m_currentIndex == m_overflowIndex
        && m_overflowIndex != -1 && m_overflowMenu && m_overflowMenu->isVisible();
    state.overflowAction = state.overflowOpen ? m_overflowMenu->activeAction() : nullptr;
    state.currentMenu = m_currentMenu;
    state.searchQuery = m_searchLineEdit ? m_searchLineEdit->text() : QString();
    return state;
}

void AppMenuButtonGroup::restoreMenuRebuildState(const MenuRebuildState &state)
{
    const int indexToRestore = state.searchOpen && m_searchIndex != -1 ? m_searchIndex : -1;
    if (indexToRestore != -1) {
        setCurrentIndex(indexToRestore);
        m_currentMenu = state.currentMenu;

        if (AppMenuButton *button = getAppMenuButton(m_currentIndex)) {
            button->setChecked(true);
        }

        if (state.searchVisible) {
            m_searchUiVisible = true;
        }

        if (state.searchOpen && !state.searchQuery.isEmpty() && m_searchLineEdit) {
            m_searchLineEdit->setText(state.searchQuery);
            m_searchDebounceTimer->start();
        }
    } else if (state.searchOpen && m_searchMenu && m_searchMenu->isVisible()) {
        // The rebuilt menu no longer has a search button, so don't leave
        // its popup visible without a corresponding control.
        m_searchMenu->hide();
    }
}

void AppMenuButtonGroup::scheduleMenuRebuildPopupRestoration(const MenuRebuildState &state, bool rebuildButtons)
{
    if (state.searchOpen && state.searchVisible) {
        // The search button may have moved during the rebuild. Reposition the
        // still-open popup after the layout has had a chance to update geometry.
        QTimer::singleShot(0, this, [this]() {
            if (m_searchMenu && m_searchMenu->isVisible() && m_searchButton) {
                repositionSearchMenu();
            }
        });
    }

    if (state.overflowOpen && rebuildButtons) {
        // Recreate the overflow popup only if the rebuilt layout still needs it.
        // QAction pointers remain valid only while the model keeps the action.
        QTimer::singleShot(0, this, [this, savedAction = state.overflowAction]() {
            if (!overflowing() || !m_overflowButton || !m_overflowButton->isVisible()) {
                return;
            }

            triggerOverflow();

            if (m_overflowMenu && savedAction && m_overflowMenu->actions().contains(savedAction)) {
                m_overflowMenu->setActiveAction(savedAction);
            }
        });
    }
}

void AppMenuButtonGroup::updateAppMenuModel()
{
    m_search->invalidateCandidates();

    auto *deco = qobject_cast<Decoration *>(decoration());
    if (!deco) {
        return;
    }
    auto decoratedClient = deco->window();

    // Don't display AppMenu in modal windows.
    if (decoratedClient->isModal()) {
        m_resetTimer->start();
        return;
    }

    if (!decoratedClient->hasApplicationMenu()) {
        // Defer reset to avoid flicker during window closure
        m_resetTimer->start();
        return;
    }

    if (m_appMenuModel) {
        QMenu *menu = m_appMenuModel->menu();
        if (!menu) {
            // Defer reset to avoid flicker during window closure
            m_resetTimer->start();
            return;
        }

        const auto actions = menu->actions();
        const int menuActionCount = actions.count();

        // Preserve current menu state if possible.
        const MenuRebuildState savedState = captureMenuRebuildState();

        // Rebuild when the menu's action identity or order changes, even if
        // the number of actions stays the same. Otherwise an open overflow
        // popup could keep showing actions from the previous structure.
        bool actionsChanged = false;
        if (m_textButtons.count() == menuActionCount) {
            for (int i = 0; i < menuActionCount; ++i) {
                const auto &textButton = m_textButtons.at(i);
                if (!textButton || textButton->action() != actions.at(i)) {
                    actionsChanged = true;
                    break;
                }
            }
        }

        // Try in-place update only while the action structure is unchanged.
        const bool searchStateMatches = (m_searchButton.isNull() == !deco->searchEnabled());
        const bool rebuildButtons = actionsChanged
            || m_textButtons.count() != menuActionCount
            || m_textButtons.isEmpty() || !searchStateMatches;

        if (!rebuildButtons) {
            int actionIdx = 0;
            for (auto &textButton : std::as_const(m_textButtons)) {
                if (!textButton) {
                    actionIdx++;
                    continue;
                }
                QAction *itemAction = actions.at(actionIdx++);
                textButton->setAction(itemAction);
                textButton->setText(itemAction->text().trimmed());
                // Skip items with empty labels (The first item in a Gtk app)
                if (itemAction->text().isEmpty()) {
                    textButton->setEnabled(false);
                    textButton->setVisible(false);
                } else {
                    textButton->setEnabled(itemAction->isEnabled());
                    textButton->setVisible(true);
                }
            }
        } else {
            resetButtons(false); // Preserve the search popup while rebuilding buttons

            // Populate
            for (int i = 0; i < menuActionCount; ++i) {
                QAction *itemAction = actions.at(i);
                const QString itemLabel = itemAction->text().trimmed();

                TextButton *b = new TextButton(deco, i, this);
                b->setText(itemLabel);
                b->setAction(itemAction);
                b->setOpacity(m_opacity);

                // Skip items with empty labels (The first item in a Gtk app)
                if (itemLabel.isEmpty()) {
                    b->setEnabled(false);
                    b->setVisible(false);
                } else {
                    b->setEnabled(itemAction->isEnabled());
                }

                m_textButtons.append(b);
                addButton(QPointer<KDecoration3::DecorationButton>(b));
            }

            if (menuActionCount > 0) {
                m_overflowIndex = menuActionCount;
                m_overflowButton = new MenuOverflowButton(deco, m_overflowIndex, this);
                addButton(QPointer<KDecoration3::DecorationButton>(m_overflowButton));

                if (deco->searchEnabled()) {
                    m_searchIndex = menuActionCount + 1;
                    m_searchButton = new SearchButton(deco, m_searchIndex, this);
                    addButton(QPointer<KDecoration3::DecorationButton>(m_searchButton));
                }
            }
        }

        if (menuActionCount > 0) {
            m_resetTimer->stop();
            m_menuLoadFallbackTimer->stop();
            m_menuLoadedOnce = true;
        }

        restoreMenuRebuildState(savedState);
        Q_EMIT menuUpdated();
        scheduleMenuRebuildPopupRestoration(savedState, rebuildButtons);
    }
}


void AppMenuButtonGroup::setHamburgerMenu(bool value)
{
    m_hamburgerMenu = value;
}

void AppMenuButtonGroup::updateOverflow(QRectF availableRect)
{
    if (m_inUpdateOverflow) {
        return;
    }
    // menuUpdated can synchronously trigger another geometry update.
    const QScopedValueRollback<bool> guard(m_inUpdateOverflow, true);

    const qreal availableWidth = availableRect.width();

    qreal fixedWidth = 0;
    if (m_searchButton && m_searchButton->isVisible()) {
        fixedWidth += m_searchButton->geometry().width();
    }

    bool showOverflow = m_hamburgerMenu;
    qreal currentVisibleWidth = fixedWidth;

    int lastFitIndex = -1;
    if (!m_hamburgerMenu) {
        const qreal overflowBtnWidth = m_overflowButton ? m_overflowButton->geometry().width() : 0;
        const qreal spaceWithoutOverflow = availableWidth - fixedWidth;
        const qreal spaceWithOverflow = spaceWithoutOverflow - overflowBtnWidth;

        qreal totalTextWidth = 0;
        qreal visibleTextWidthInOverflow = 0;
        int enabledCount = 0;
        bool fitsInOverflowSpace = true;

        const int buttonCount = m_textButtons.size();

        for (int i = 0; i < buttonCount; ++i) {
            auto &tb = m_textButtons[i];
            if (tb && tb->isEnabled()) {
                enabledCount++;
                const qreal w = tb->geometry().width();
                totalTextWidth += w;

                if (fitsInOverflowSpace) {
                    if (visibleTextWidthInOverflow + w <= spaceWithOverflow) {
                        visibleTextWidthInOverflow += w;
                        lastFitIndex = i;
                    } else {
                        fitsInOverflowSpace = false;
                    }
                }
            }
        }

        if (enabledCount > 0 && totalTextWidth > spaceWithoutOverflow) {
            showOverflow = true;
            currentVisibleWidth += visibleTextWidthInOverflow;
        } else if (enabledCount > 0) {
            showOverflow = false;
            currentVisibleWidth += totalTextWidth;
        } else {
            showOverflow = false;
        }
    }

    // Single unified pass to update text button visibilities
    const int buttonCount = m_textButtons.size();
    for (int i = 0; i < buttonCount; ++i) {
        auto &tb = m_textButtons[i];
        if (!tb) {
            continue;
        }
        const bool targetVisible = tb->isEnabled() && (!showOverflow || i <= lastFitIndex);
        if (tb->isVisible() != targetVisible) {
            tb->setVisible(targetVisible);
        }
    }

    if (m_overflowButton) {
        if (m_overflowButton->isVisible() != showOverflow) {
            m_overflowButton->setVisible(showOverflow);
        }
        if (showOverflow) {
            currentVisibleWidth += m_overflowButton->geometry().width();
        }
    }
    setOverflowing(showOverflow);

    if (m_visibleWidth != currentVisibleWidth) {
        m_visibleWidth = currentVisibleWidth;
        Q_EMIT menuUpdated();
    }
}

qreal AppMenuButtonGroup::visibleWidth() const
{
    return m_visibleWidth;
}

bool AppMenuButtonGroup::menuLoadedOnce() const
{
    return m_menuLoadedOnce;
}

bool AppMenuButtonGroup::isWaitingForMenu() const
{
    return (m_menuLoadFallbackTimer && m_menuLoadFallbackTimer->isActive()) || (m_resetTimer && m_resetTimer->isActive());
}

void AppMenuButtonGroup::popupMenu(QMenu *menu, int buttonIndex)
{
    m_buttonIndexWaitingForPopup = -1;
    // Stop any caching that may be in progress from a previously opened menu.
    m_appMenuModel->stopCaching();

    auto *deco = qobject_cast<Decoration *>(decoration());
    AppMenuButton *button = getAppMenuButton(buttonIndex);

    if (!menu || !deco || !button) {
        return;
    }

    QPointer<QMenu> oldMenu = m_currentMenu;
    AppMenuButton *oldButton = getAppMenuButton(m_currentIndex);

    // 1. Set the new internal state. This must happen before popup for positioning.
    setCurrentIndex(buttonIndex);
    button->setChecked(true);
    m_currentMenu = menu;

    // 2. Calculate position and show the new menu. This must happen before hiding the old one to prevent flicker.
    if (auto navMenu = qobject_cast<NavigableMenu *>(menu)) {
        connect(navMenu, &NavigableMenu::hitLeft, this, &AppMenuButtonGroup::onHitLeft, Qt::UniqueConnection);
        connect(navMenu, &NavigableMenu::hitRight, this, &AppMenuButtonGroup::onHitRight, Qt::UniqueConnection);
    }
    if (menu != m_searchMenu) {
        menu->installEventFilter(this);
    }

    KDecoration3::Positioner positioner;
    // Keyboard activation can target an item hidden in the overflow/hamburger menu.
    const auto *anchorButton = !button->isVisible() && m_overflowButton && m_overflowButton->isVisible()
        ? m_overflowButton.data() : button;
    positioner.setAnchorRect(anchorButton->geometry());
    // KWin uses the current width to align RTL popups before QMenu lays them out.
    menu->adjustSize();
    deco->popup(positioner, menu);
    

    if (buttonIndex == m_searchIndex && m_searchLineEdit) {
        m_searchLineEdit->setFocus();
        m_searchUiVisible = true;
    }

    // 3. Connect the hide signal for the new menu.
    connect(menu, &QMenu::aboutToHide, this, &AppMenuButtonGroup::onMenuAboutToHide, Qt::UniqueConnection);

    // 4. Clean up the old menu and button state.
    if (oldMenu && oldMenu != menu) {
        if (auto oldNavMenu = qobject_cast<NavigableMenu *>(oldMenu)) {
            disconnect(oldNavMenu, &NavigableMenu::hitLeft, this, &AppMenuButtonGroup::onHitLeft);
            disconnect(oldNavMenu, &NavigableMenu::hitRight, this, &AppMenuButtonGroup::onHitRight);
        }
        disconnect(oldMenu, &QMenu::aboutToHide, this, &AppMenuButtonGroup::onMenuAboutToHide);
        if (m_searchMenu && oldMenu == m_searchMenu) {
            m_searchUiVisible = false;
        }
        oldMenu->hide();
    }
    if (oldButton && oldButton != button) {
        oldButton->setChecked(false);
    }

    // When the search menu is shown, trigger deep caching after a short delay
    // to make subsequent searches faster.
    m_delayedCacheTimer->stop();
    m_buttonIndexOfMenuToCache = buttonIndex;
    m_delayedCacheTimer->start();
}

void AppMenuButtonGroup::handleMenuButtonTrigger(int buttonIndex)
{
    if (buttonIndex < 0 || !m_appMenuModel || !m_appMenuModel->menu() || buttonIndex >= m_appMenuModel->menu()->actions().count()) {
        return; // Index out of bounds
    }

    QAction *itemAction = m_appMenuModel->menu()->actions().at(buttonIndex);
    if (itemAction && itemAction->menu()) {
        QMenu *actionMenu = itemAction->menu();
        // If the menu is empty, we need to load it just-in-time.
        if (actionMenu->actions().isEmpty()) {
            // If we are already waiting for a different menu, cancel the old one.
            if (m_buttonIndexWaitingForPopup != -1 && m_buttonIndexWaitingForPopup != buttonIndex) {
                m_buttonIndexWaitingForPopup = -1;
            }

            // If we are already waiting for this menu, do nothing.
            if (m_buttonIndexWaitingForPopup == buttonIndex) {
                return;
            }

            m_buttonIndexWaitingForPopup = buttonIndex;
            m_appMenuModel->loadSubMenu(actionMenu);
            return; // Abort the trigger; the onSubMenuReady slot will re-trigger later.
        } else {
            // Menu is already loaded, show it.
            popupMenu(actionMenu, buttonIndex);
        }
    }
}

void AppMenuButtonGroup::handleSearchTrigger()
{
    if (m_currentIndex == m_searchIndex) {
        if (m_searchMenu) m_searchMenu->hide();
        return;
    }
    if (!m_searchMenu) {
        setupSearchMenu();
    }
    popupMenu(m_searchMenu, m_searchIndex);
}

void AppMenuButtonGroup::handleOverflowTrigger()
{
    // A latent bug would cause this to show a menu with all items if triggered
    // while the overflow button is invisible. This guard prevents that.
    if (!overflowing()) {
        return;
    }

    closeOverflowMenu();
    if (m_overflowMenu) {
        return; // A hide callback has already opened a replacement.
    }
    if (!overflowing() || !m_overflowButton || !m_overflowButton->isVisible() || !m_overflowButton->isEnabled()) {
        return; // A hide callback may have changed the button layout.
    }

    auto *actionMenu = qobject_cast<Decoration *>(decoration())->createNavigableMenu();
    actionMenu->setAttribute(Qt::WA_DeleteOnClose);
    m_overflowMenu = actionMenu;

    if (m_appMenuModel && m_appMenuModel->menu()) {
        int overflowStartsAt = 0;
        // Find the first non-visible button to determine where the overflow starts
        for (auto &textButton : std::as_const(m_textButtons)) {
            if (textButton && textButton->isEnabled() && !textButton->isVisible()) {
                overflowStartsAt = textButton->buttonIndex();
                break;
            }
        }

        const auto actions = m_appMenuModel->menu()->actions();
        const int actionCount = actions.count();
        for (int i = overflowStartsAt; i < actionCount; ++i) {
            actionMenu->addAction(actions.at(i));
        }
    }

    popupMenu(actionMenu, m_overflowIndex);
}

void AppMenuButtonGroup::trigger(int buttonIndex)
{
    m_appMenuModel->cancelActivationRequest();
    cancelMenuActivation();
    // The button is checked in popupMenu, but we need to check it here
    // for the case where the menu is not yet loaded.
    AppMenuButton *button = getAppMenuButton(buttonIndex);

    if (!button) {
        return;
    }

    if (buttonIndex == m_searchIndex) {
        handleSearchTrigger();
    } else if (buttonIndex == m_overflowIndex) {
        handleOverflowTrigger();
    } else {
        handleMenuButtonTrigger(buttonIndex);
    }
}

void AppMenuButtonGroup::triggerOverflow()
{
    trigger(m_overflowIndex);
}

// FIXME TODO doesn't work on submenu
bool AppMenuButtonGroup::eventFilter(QObject *watched, QEvent *event)
{
    // Event handling for the search bar's QLineEdit
     if (watched == m_searchLineEdit) {
        if (event->type() == QEvent::KeyPress) {
            auto *keyEvent = static_cast<QKeyEvent *>(event);

            // Forward Left/Right key events to m_searchMenu when at the line boundaries
            if ((keyEvent->key() == Qt::Key_Left || keyEvent->key() == Qt::Key_Right) &&
                keyEvent->modifiers() == Qt::NoModifier)
            {
                bool atBoundary = (keyEvent->key() == Qt::Key_Left && m_searchLineEdit->cursorPosition() == 0)
                || (keyEvent->key() == Qt::Key_Right && m_searchLineEdit->cursorPosition() == m_searchLineEdit->text().length());
                
                if (atBoundary) {
                    QApplication::sendEvent(m_searchMenu, keyEvent);
                    return true;
                }
                return false;
            }
        
        }
        return false;
    }

    auto *menu = qobject_cast<QMenu *>(watched);

    if (!menu) {
        return KDecoration3::DecorationButtonGroup::eventFilter(watched, event);
    }

    if (event->type() == QEvent::MouseMove) {
        if (KWindowSystem::isPlatformX11()) {
            auto *e = static_cast<QMouseEvent *>(event);
            auto *deco = qobject_cast<Decoration *>(decoration());
            if (deco) {
                // Forward a constructed HoverEvent to the decoration to handle.
                // This is a workaround for X11 where the decoration does not receive
                // hover events while a menu is open.
                QPointF localPos = e->globalPosition() - deco->windowPos();
                localPos.setY(localPos.y() + deco->titleBarHeight());
                
                QHoverEvent hoverEvent(QEvent::HoverMove, localPos, e->globalPosition(), localPos, e->modifiers(), static_cast<const QPointingDevice *>(e->device()));
                QApplication::sendEvent(deco, &hoverEvent);
            }
        }
        return false;
    } 

    return KDecoration3::DecorationButtonGroup::eventFilter(watched, event);
}

bool AppMenuButtonGroup::isMenuOpen() const
{
    return 0 <= m_currentIndex;
}

void AppMenuButtonGroup::unPressAllButtons()
{
    for (auto &tb : std::as_const(m_textButtons)) {
        if (tb) tb->forceUnpress();
    }
    if (m_overflowButton) {
        m_overflowButton->forceUnpress();
    }
    if (m_searchButton) {
        m_searchButton->forceUnpress();
    }
}

void AppMenuButtonGroup::updateShowing()
{
    auto *deco = qobject_cast<Decoration *>(decoration());
    if (m_alwaysShow && deco && deco->showCaptionOnHover() && deco->m_captionLimited) {
        setShowing(!m_hovered || isMenuOpen());
    } else {
        setShowing(m_alwaysShow || m_hovered || isMenuOpen());
    }
}

void AppMenuButtonGroup::onMenuAboutToHide()
{
    cancelMenuActivation();
    m_buttonIndexWaitingForPopup = -1;
    QMenu *menu = qobject_cast<QMenu *>(sender());
    if (!menu) {
        return;
    }

    if (auto navMenu = qobject_cast<NavigableMenu *>(menu)) {
        disconnect(navMenu, &NavigableMenu::hitLeft, this, &AppMenuButtonGroup::onHitLeft);
        disconnect(navMenu, &NavigableMenu::hitRight, this, &AppMenuButtonGroup::onHitRight);
    }

    if (menu != m_searchMenu) {
        menu->removeEventFilter(this);
    }

    if (menu == m_searchMenu && m_searchLineEdit) {
        m_searchDebounceTimer->stop();
        m_searchLineEdit->blockSignals(true);
        m_searchLineEdit->clear();
        m_searchLineEdit->blockSignals(false);
        m_searchUiVisible = false;
        m_search->reset();
    }

    if (AppMenuButton *currentButton = getAppMenuButton(m_currentIndex)) {
        currentButton->setChecked(false);
    }
    setCurrentIndex(-1);
    m_currentMenu = nullptr;
    m_hoveredButton = nullptr;
}

void AppMenuButtonGroup::onHitLeft()
{
    int desiredIndex = findNextVisibleButtonIndex(m_currentIndex, false);
    trigger(desiredIndex);
}

void AppMenuButtonGroup::onHitRight()
{
    int desiredIndex = findNextVisibleButtonIndex(m_currentIndex, true);
    trigger(desiredIndex);
}

void AppMenuButtonGroup::onShowingChanged(bool showing)
{
    if (m_animationEnabled) {
        const QAbstractAnimation::Direction dir = showing ? QAbstractAnimation::Forward : QAbstractAnimation::Backward;
        if (m_animation->state() == QAbstractAnimation::Running && m_animation->direction() != dir) {
            m_animation->stop();
        }
        m_animation->setDirection(dir);
        if (m_animation->state() != QAbstractAnimation::Running) {
            m_animation->start();
        }
    } else {
        setOpacity(showing ? 1 : 0);
    }
}

void AppMenuButtonGroup::filterMenu(const QString &text)
{
    if (!m_searchMenu || !m_searchLineEdit) {
        return;
    }

    const auto *deco = qobject_cast<const Decoration *>(decoration());
    AppMenuSearch::FilterOptions options;
    options.ignoreTopLevel = deco && deco->searchIgnoreTopLevel();
    options.ignoreSubMenus = deco && deco->searchIgnoreSubMenus();
    options.showDisabledActions = deco && deco->showDisabledActions();
    options.fuzzyMatching = deco && deco->searchFuzzyMatching();

    m_search->filter(text, options);

    m_searchLineEdit->setClearButtonEnabled(!text.isEmpty());
}

void AppMenuButtonGroup::onSubMenuReady(QMenu *menu)
{
    if (!m_activationPath.isEmpty()
        && (!m_activationWaitingAction || m_activationWaitingAction->menu() == menu)) {
        QTimer::singleShot(0, this, &AppMenuButtonGroup::continueMenuActivation);
    }
    m_search->invalidateCandidates();

    if (m_searchUiVisible && m_search->hasValidQuery()) {
        if (!m_searchDebounceTimer->isActive()) {
            m_searchDebounceTimer->start();
        }
    }

    if (m_buttonIndexWaitingForPopup < 0 || !m_appMenuModel || !m_appMenuModel->menu()) {
        return;
    }

    const auto actions = m_appMenuModel->menu()->actions();
    if (m_buttonIndexWaitingForPopup >= actions.count()) {
        m_buttonIndexWaitingForPopup = -1;
        return;
    }

    QAction *action = actions.at(m_buttonIndexWaitingForPopup);
    if (action && action->menu() == menu) {
        // Clear the wait before retrying, since an empty menu can load again.
        const int buttonIndex = m_buttonIndexWaitingForPopup;
        m_buttonIndexWaitingForPopup = -1;

        const auto *deco = qobject_cast<Decoration *>(decoration());
        if (!deco || !deco->window()->isActive()) {
            return;
        }

        if (menu->actions().isEmpty()) {
            popupMenu(menu, buttonIndex);
        } else {
            handleMenuButtonTrigger(buttonIndex);
        }
    }
}

void AppMenuButtonGroup::cancelMenuActivation()
{
    ++m_activationGeneration;
    disconnect(m_activationHoverConnection);
    disconnect(m_activationHideConnection);
    m_activationPath.clear();
    m_activationWaitingMenu.clear();
    m_activationWaitingAction.clear();
}

void AppMenuButtonGroup::activateMenuAction(QAction *action)
{
    cancelMenuActivation();
    auto *deco = qobject_cast<Decoration *>(decoration());
    if (!deco || !deco->window()->isActive() || !action) return;

    QSet<QMenu *> visited;
    std::function<bool(QMenu *)> find = [&](QMenu *menu) {
        if (!menu || visited.contains(menu)) return false;
        visited.insert(menu);
        for (auto *item : menu->actions()) {
            if (!item->isEnabled() || !item->isVisible() || item->isSeparator()) continue;
            m_activationPath.append(item);
            if (item == action || find(item->menu())) return true;
            m_activationPath.removeLast();
        }
        return false;
    };
    if (!find(m_appMenuModel->menu())) return;

    const uint generation = m_activationGeneration;
    QTimer::singleShot(5000, this, [this, generation] {
        if (generation == m_activationGeneration) cancelMenuActivation();
    });
    if (m_activationPath.size() == 1 && !action->menu()) {
        // Activation requests reveal an item; they do not execute its command.
        popupMenu(m_appMenuModel->menu(), m_appMenuModel->menu()->actions().indexOf(action));
        if (m_currentMenu) m_currentMenu->setActiveAction(action);
        cancelMenuActivation();
        return;
    }
    const int index = m_appMenuModel->menu()->actions().indexOf(m_activationPath.first());
    handleMenuButtonTrigger(index);
    continueMenuActivation();
}

void AppMenuButtonGroup::continueMenuActivation()
{
    if (m_activationPath.isEmpty()) return;
    auto *deco = qobject_cast<Decoration *>(decoration());
    if (!deco || !deco->window()->isActive()
        || (m_activationWaitingMenu && (!m_activationWaitingMenu->isVisible()
            || m_activationWaitingMenu->activeAction() != m_activationWaitingAction))) {
        cancelMenuActivation();
        return;
    }
    QMenu *parent = m_activationPath.first() ? m_activationPath.first()->menu() : nullptr;
    if (!parent || !parent->isVisible()) return;
    const QPointer<QAction> completedWait = m_activationWaitingAction;
    disconnect(m_activationHoverConnection);
    disconnect(m_activationHideConnection);
    m_activationWaitingMenu.clear();
    m_activationWaitingAction.clear();
    for (qsizetype i = 1; i < m_activationPath.size(); ++i) {
        auto *action = m_activationPath.at(i).data();
        if (!action || !parent->actions().contains(action) || !action->isVisible() || !action->isEnabled()) {
            cancelMenuActivation();
            return;
        }
        parent->setActiveAction(action);
        auto *child = action->menu();
        if (!child) break;
        if (child->actions().isEmpty()) {
            if (completedWait == action) {
                cancelMenuActivation();
                return;
            }
            m_activationWaitingMenu = parent;
            m_activationWaitingAction = action;
            m_activationHoverConnection = connect(parent, &QMenu::hovered, this, [this, expected = QPointer<QAction>(action)](QAction *hovered) {
                if (hovered != expected) cancelMenuActivation();
            });
            m_activationHideConnection = connect(parent, &QMenu::aboutToHide, this, [this] { cancelMenuActivation(); });
            m_appMenuModel->loadSubMenu(child);
            return;
        }
        if (!child->isVisible()) {
            const auto key = parent->layoutDirection() == Qt::RightToLeft ? Qt::Key_Left : Qt::Key_Right;
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(parent, &event);
        }
        if (!child->isVisible()) { cancelMenuActivation(); return; }
        parent = child;
    }
    cancelMenuActivation();
}

void AppMenuButtonGroup::onSearchTimerTimeout()
{
    if (m_searchLineEdit) {
        filterMenu(m_searchLineEdit->text());
    }
}

AppMenuButton *AppMenuButtonGroup::getAppMenuButton(int index) const
{
    if (index == m_searchIndex) {
        return m_searchButton;
    } else if (index == m_overflowIndex) {
        return m_overflowButton;
    } else if (index >= 0 && index < m_textButtons.count()) {
        return m_textButtons.at(index);
    }
    return nullptr;
}

int AppMenuButtonGroup::findNextVisibleButtonIndex(int currentIndex, bool forward) const
{
    int maxIndex = std::max({static_cast<int>(m_textButtons.count() - 1), m_overflowIndex, m_searchIndex});

    if (maxIndex < 0) {
        return -1;
    }

    bool isRtl = QGuiApplication::layoutDirection() == Qt::RightToLeft;
    // In RTL, the "next" button visually (forward=true) is at a lower index.
    int step = (forward ^ isRtl) ? 1 : -1;

    // Start from the next button, not the current one
    int newIndex = currentIndex + step;

    for (int i = 0; i <= maxIndex; ++i) {
        // Wrap around logic
        if (newIndex < 0) {
            newIndex = maxIndex;
        } else if (newIndex > maxIndex) {
            newIndex = 0;
        }

        if (AppMenuButton *button = getAppMenuButton(newIndex)) {
            if (button->isVisible() && button->isEnabled()) {
                return newIndex;
            }
        }

        newIndex += step;
    }

    return currentIndex; // Fallback to current index if no other visible button is found
}

void AppMenuButtonGroup::handleHoverMove(const QPointF &pos)
{
    if (!isMenuOpen()) {
        return;
    }

    KDecoration3::DecorationButton *newHoveredButton = buttonAt(pos.toPoint());

    if (m_hoveredButton != newHoveredButton) {
        m_buttonIndexWaitingForPopup = -1;
        m_hoveredButton = newHoveredButton;

        if (m_hoveredButton) {
            // All buttons in this group are AppMenuButtons
            auto *appMenuButton = qobject_cast<AppMenuButton *>(m_hoveredButton.data());
            if (appMenuButton && m_currentIndex != appMenuButton->buttonIndex()
                && appMenuButton->isVisible()
                && appMenuButton->isEnabled()
            ) {
                trigger(appMenuButton->buttonIndex());
            }
        }
    }
}

} // namespace Material
