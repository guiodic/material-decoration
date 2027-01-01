/*
 * Copyright (C) 2025 Guido Iodice <guido[dot]iodice[at]gmail[dot]com>
 * Copyright (C) 2020 Chris Holland <zrenfire@gmail.com>
 * Copyright (C) 2018 Vlad Zagorodniy <vladzzag@gmail.com>
 * Copyright (C) 2014 Hugo Pereira Da Costa <hugo.pereira@free.fr>
 * Copyright (C) 2014 Martin Gräßlin <mgraesslin@kde.org>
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

#include <algorithm>
#include <atomic>
#include <list>
#include <optional>

// own
#include "Decoration.h"
#include "DrawHelper.h"
#include "TilingPopup.h"
#include "TilingController.h"
#include "WindowState.h"
#include "WindowInfoService.h"
#include "AppMenuButtonGroup.h"
#include "BoxShadowHelper.h"
#include "BuildConfig.h"
#include "Button.h"
#include "NavigableMenu.h"
#include "ButtonCornerEdges.h"
#include "TextButton.h"
#include "InternalSettings.h"
#include "SettingsProvider.h"
#include "Material.h"
#include "PixelSnapper.h"

// KDecoration
#include <KDecoration3/DecoratedWindow>
#include <KDecoration3/DecorationButton>
#include <KDecoration3/DecorationButtonGroup>
#include <KDecoration3/DecorationSettings>
#include <KDecoration3/DecorationShadow>
#include <KDecoration3/ScaleHelpers>

// KF
#include <KWindowSystem>
#include <KLocalizedString>

// Qt
#include <QApplication>
#include <QDebug>
#include <QtMath>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegion>
#include <QSharedPointer>
#include <QScopedValueRollback>
#include <QWheelEvent>
#include <QTimer>
#include <QThread>
#include <QToolTip>
#include <QCursor>
#include <QMetaMethod>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>

namespace Material
{
 

namespace
{

struct ShadowParams
{
    ShadowParams() = default;

    ShadowParams(const QPoint &offset, int radius, qreal opacity)
        : offset(offset)
        , radius(radius)
        , opacity(opacity) {}

    QPoint offset;
    int radius = 0;
    qreal opacity = 0;
};

struct CompositeShadowParams
{
    CompositeShadowParams() = default;

    CompositeShadowParams(
            const QPoint &offset,
            const ShadowParams &shadow1,
            const ShadowParams &shadow2)
        : offset(offset)
        , shadow1(shadow1)
        , shadow2(shadow2) {}

    bool isNone() const {
        return qMax(shadow1.radius, shadow2.radius) == 0;
    }

    QPoint offset;
    ShadowParams shadow1;
    ShadowParams shadow2;
};

const CompositeShadowParams s_shadowParams[] = {
    // None
    CompositeShadowParams(),
    // Small
    CompositeShadowParams(
        QPoint(0, 4),
        ShadowParams(QPoint(0, 0), 16, 1),
        ShadowParams(QPoint(0, -2), 8, 0.4)),
    // Medium
    CompositeShadowParams(
        QPoint(0, 8),
        ShadowParams(QPoint(0, 0), 32, 0.9),
        ShadowParams(QPoint(0, -4), 16, 0.3)),
    // Large
    CompositeShadowParams(
        QPoint(0, 12),
        ShadowParams(QPoint(0, 0), 48, 0.8),
        ShadowParams(QPoint(0, -6), 24, 0.2)),
    // Very large
    CompositeShadowParams(
        QPoint(0, 16),
        ShadowParams(QPoint(0, 0), 64, 0.7),
        ShadowParams(QPoint(0, -8), 32, 0.1)),
};

inline CompositeShadowParams lookupShadowParams(int size)
{
    switch (size) {
    case InternalSettings::ShadowNone:
        return s_shadowParams[0];
    case InternalSettings::ShadowSmall:
        return s_shadowParams[1];
    case InternalSettings::ShadowMedium:
        return s_shadowParams[2];
    default:
    case InternalSettings::ShadowLarge:
        return s_shadowParams[3];
    case InternalSettings::ShadowVeryLarge:
        return s_shadowParams[4];
    }
}

template <typename ButtonType, typename Func>
void forEachButton(KDecoration3::DecorationButtonGroup *buttonGroup, Func f)
{
    if (!buttonGroup) {
        return;
    }
    for (auto *decoButton : buttonGroup->buttons()) {
        if (auto *button = qobject_cast<ButtonType *>(decoButton)) {
            f(button);
        }
    }
}

} // anonymous namespace

static std::atomic<int> s_decoCount(0);

struct ShadowCacheKey {
    QColor color;
    int size;
    int strength;
    qreal cornerRadius;
    Qt::Edges excludedEdges;
    bool preview;

    bool operator==(const ShadowCacheKey &) const = default;
};

struct ShadowCacheEntry {
    ShadowCacheKey key;
    std::shared_ptr<KDecoration3::DecorationShadow> shadow;
};

// The cache is accessed only from the GUI thread.
static std::list<ShadowCacheEntry> s_shadowCache;
static constexpr size_t s_shadowCacheLimit = 8;

Decoration::Decoration(QObject *parent, const QVariantList &args)
    : KDecoration3::Decoration(parent, args)
    , m_internalSettings(nullptr)
{
    ++s_decoCount;
    m_buttonGeometryUpdateTimer.setSingleShot(true);
    connect(&m_buttonGeometryUpdateTimer, &QTimer::timeout, this, &Decoration::updateButtonsGeometry);
}

Decoration::~Decoration()
{
    Q_ASSERT_X(qApp && QThread::currentThread() == qApp->thread(),
               Q_FUNC_INFO, "The shadow cache must be accessed from the GUI thread");
    int count = --s_decoCount;
    if (count <= 0) {
        Q_ASSERT_X(count >= 0, "Decoration::~Decoration()", "s_decoCount became negative, indicating a logic error!");
        if (count < 0) {
            s_decoCount.store(0); // defensive reset
        }
        s_shadowCache.clear();
    }
}

bool Decoration::isTilingPopupVisible() const
{
    return m_tilingPopupOpening || (m_tilingPopup && m_tilingPopup->isVisible());
}

NavigableMenu *Decoration::createNavigableMenu(QWidget *parent)
{
    auto *menu = new NavigableMenu(this, parent);
    connect(this, &Decoration::menuPaletteSettingsChanged, menu, &NavigableMenu::updateMenuPalette);
    return menu;
}

bool Decoration::showTilingPopup(const QRectF &anchor, bool fromHover)
{
    if (!m_internalSettings || !(fromHover ? m_internalSettings->tilingPopupHoverEnabled() : m_internalSettings->longPressEnabled())) return false;
    const bool scriptAvailable = tilingScriptAvailable();
    if (scriptAvailable && !canTileWindow(this)) return false;
    if (isTilingPopupVisible()) return true;
    m_tilingPopupHoverMonitor.stop();
    m_tilingPopupOutsideTime.invalidate();
    if (fromHover) {
        m_tilingPopupHoverMonitor.disconnect(this);
        m_tilingPopupHoverMonitor.setInterval(50);
        // Popup grabs can clear the button hover state. Check the actual cursor
        // position so crossing from the button to the menu does not close it.
        connect(&m_tilingPopupHoverMonitor, &QTimer::timeout, this, [this, anchor] {
            const auto cursor = QCursor::pos();
            const auto origin = parent()->property("frameGeometry").toRectF().topLeft();
            const bool inside = anchor.translated(origin).contains(cursor) ||
                (m_tilingPopup && m_tilingPopup->isVisible() && m_tilingPopup->frameGeometry().contains(cursor));
            if (!m_internalSettings->tilingPopupHoverEnabled()) {
                closeTilingPopup();
            } else if (inside || QApplication::mouseButtons() != Qt::NoButton) {
                m_tilingPopupOutsideTime.invalidate();
            } else if (!m_tilingPopupOutsideTime.isValid()) {
                m_tilingPopupOutsideTime.start();
            } else if (m_tilingPopupOutsideTime.elapsed() >= 500) {
                closeTilingPopup();
            }
        });
        m_tilingPopupHoverMonitor.start();
    }
    // Pin the button before opening the popup and before
    // forceUnpress() can temporarily clear the physical hover state.
    m_tilingPopupOpening = true;
    Q_EMIT tilingPopupVisibilityChanged(true);
    CustomTilingLayout layout;
    const bool available = scriptAvailable && fetchTilingLayout(this, layout);
    m_tilingPopupOpening = false;
    if (!available) {
        m_tilingPopupHoverMonitor.stop();
        const QString message = i18nd("materialdecoration", "Enable the Material Tiling Popup script in System Settings > Window Management > KWin Scripts.");
        Q_EMIT tilingPopupUnavailable(message);
        Q_EMIT tilingPopupVisibilityChanged(false);
        QToolTip::showText(QCursor::pos(), message);
        return true;
    }
    if (!m_tilingPopup) {
        m_tilingPopup = std::make_unique<TilingPopup>();
        const auto updatePalette = [this] {
            m_tilingPopup->setPalette(m_internalSettings->menusFollowDecorationColors() ? window()->palette() : QPalette());
        };
        connect(window(), &KDecoration3::DecoratedWindow::paletteChanged, m_tilingPopup.get(), updatePalette);
        connect(this, &Decoration::menuPaletteSettingsChanged, m_tilingPopup.get(), updatePalette);
        connect(m_tilingPopup.get(), &QMenu::aboutToShow, this, [this] { Q_EMIT tilingPopupVisibilityChanged(true); });
        connect(m_tilingPopup.get(), &QMenu::aboutToHide, this, [this] {
            m_tilingPopupHoverMonitor.stop();
            Q_EMIT tilingPopupVisibilityChanged(false);
        });
        connect(m_tilingPopup.get(), &TilingPopup::keyboardNavigationStarted, this, [this] {
            m_tilingPopupHoverMonitor.stop();
        });
        connect(m_tilingPopup.get(), &TilingPopup::customZoneSelected, this, [this](const QString &id) {
            QTimer::singleShot(0, this, [this, id] {
                if (!tileCustomWindow(this, id)) QToolTip::showText(QCursor::pos(), i18nd("materialdecoration", "The custom tile is unavailable. Open the popup again."));
            });
        });
        connect(m_tilingPopup.get(), &TilingPopup::zoneSelected, this, [this](Qt::Edges edges) {
            // Defer the geometry change until the menu has released its grab.
            QTimer::singleShot(0, this, [this, edges] { tileWindow(this, edges); });
        });
    }
    m_tilingPopup->setCustomLayout(layout);
    m_tilingPopup->setZoneCornerRadius(m_internalSettings->cornerRadius());
    m_tilingPopup->setSquareCornersTiled(m_internalSettings->squareCornersTiled());
    m_tilingPopup->setAnimationSettings(animationsEnabled(), animationsDuration());
    m_tilingPopup->setPalette(m_internalSettings->menusFollowDecorationColors() ? window()->palette() : QPalette());
    KDecoration3::Positioner positioner;
    positioner.setAnchorRect(anchor);
    popup(positioner, m_tilingPopup.get());
    return true;
}

void Decoration::closeTilingPopup()
{
    m_tilingPopupHoverMonitor.stop();
    if (!isTilingPopupVisible()) return;
    m_tilingPopupOpening = false;
    if (m_tilingPopup && m_tilingPopup->isVisible()) {
        m_tilingPopup->hide();
    } else {
        Q_EMIT tilingPopupVisibilityChanged(false);
    }
}

void Decoration::setupMenu()
{
    auto repaintTitleBar = [this] {
        update(titleBar());
    };

    m_menuButtons = new AppMenuButtonGroup(this);
    connect(m_menuButtons, &AppMenuButtonGroup::menuUpdated,
            this, &Decoration::updateButtonsGeometry);
    connect(m_menuButtons, &AppMenuButtonGroup::opacityChanged,
            this, repaintTitleBar);
    connect(m_menuButtons, &AppMenuButtonGroup::alwaysShowChanged,
            this, repaintTitleBar);
    m_menuButtons->updateAppMenuModel();
    m_menuButtons->setHamburgerMenu(m_internalSettings->hamburgerMenu());
}

QRectF Decoration::titleBarRect() const
{
    return QRectF(0, 0, size().width(), titleBarHeight());
}

QRectF Decoration::centerRect() const
{
    if (!m_leftButtons || !m_rightButtons) {
        return titleBarRect();
    }

    const qreal leftOffset = m_leftButtons->geometry().right();
    const qreal rightOffset = m_rightButtons->geometry().width();

    return titleBarRect().adjusted(
        leftOffset,
        0,
        -rightOffset,
        0
    );
}

void Decoration::paint(QPainter *painter, const QRectF &repaintRegion)
{
    const auto paintDecoration = [&](QPainter *target) {
        if (!window()->isShaded()) {
            paintFrameBackground(target, repaintRegion);
        }
        paintTitleBarBackground(target, repaintRegion);
        paintButtons(target, repaintRegion);
        paintCaption(target, repaintRegion);
    };

    if (!property("visualParent").isValid()) {
        paintDecoration(painter);
        return;
    }

    // The preview paints its shadow on the same device before the decoration.
    // Keep Source-mode button repainting on a separate layer so it cannot erase
    // that shadow outside a rounded corner. Match the device and transforms to
    // preserve the original antialiasing grid, including fractional scaling.
    QImage layer(painter->device()->width(), painter->device()->height(), QImage::Format_ARGB32_Premultiplied);
    if (layer.isNull()) {
        paintDecoration(painter);
        return;
    }
    layer.setDevicePixelRatio(painter->device()->devicePixelRatioF());
    layer.fill(Qt::transparent);
    {
        QPainter target(&layer);
        target.setRenderHints(painter->renderHints());
        target.setWindow(painter->window());
        target.setViewport(painter->viewport());
        target.setWorldTransform(painter->worldTransform());
        paintDecoration(&target);
    }
    painter->save();
    painter->resetTransform();
    // Composite the decoration over the shadow, applying the caller's opacity
    // once to the complete layer rather than to overlapping primitives.
    painter->setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter->drawImage(QPointF(0, 0), layer);
    painter->restore();
}

bool Decoration::init()
{    
    setInternalSettings(SettingsProvider::self()->internalSettings(this));
    connect(SettingsProvider::self(), &SettingsProvider::configChanged, this, &Decoration::reconfigure);

    // "visualParent" is an internal KWin preview detail, not a public API.
    // If KWin removes or renames it, the runtime lookup safely returns an invalid
    // QVariant. Preview artifacts may return, but the missing property itself
    // cannot cause a compilation failure or crash.
    if (property("visualParent").isValid()) {
        // KWin's preview applies the initial state but can leave later border
        // changes pending. Real windows must keep KWin's state synchronization.
        auto *previewStateTimer = new QTimer(this);
        previewStateTimer->setSingleShot(true);
        connect(this, &KDecoration3::Decoration::nextStateChanged,
                previewStateTimer, qOverload<>(&QTimer::start));
        connect(previewStateTimer, &QTimer::timeout, this, [this] {
            apply(nextState()->clone());
        });
    }

    const auto *decoratedClient = window();
    connect(decoratedClient, &KDecoration3::DecoratedWindow::resizeableChanged,
            this, &Decoration::updateResizeBorders);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::maximizeableChanged,
            this, &Decoration::updateResizeBorders);

    connect(decoratedClient, &KDecoration3::DecoratedWindow::resizeableChanged, this, [this](bool resizeable) {
        if (!resizeable) closeTilingPopup();
    });
    connect(decoratedClient, &KDecoration3::DecoratedWindow::maximizeableChanged, this, [this](bool maximizeable) {
        if (!maximizeable) closeTilingPopup();
    });

    // KWin can start an interactive move while the button is still held
    // stationary. Cancel button actions on an actual step, without depending
    // on KWin's ABI.
    if (auto *owner = parent()) {
        const auto dragSlot = metaObject()->method(metaObject()->indexOfSlot("cancelButtonActionsForDrag()"));
        const auto *ownerMeta = owner->metaObject();
        for (int i = 0; i < ownerMeta->methodCount(); ++i) {
            const auto signal = ownerMeta->method(i);
            if (signal.methodType() == QMetaMethod::Signal && signal.name() == "interactiveMoveResizeStepped") {
                connect(owner, signal, this, dragSlot);
                break;
            }
        }
    }

    m_leftButtons = new KDecoration3::DecorationButtonGroup(
        KDecoration3::DecorationButtonGroup::Position::Left,
        this,
        &Button::create);

    m_rightButtons = new KDecoration3::DecorationButtonGroup(
        KDecoration3::DecorationButtonGroup::Position::Right,
        this,
        &Button::create);

    setupMenu();

    connect(decoratedClient, &KDecoration3::DecoratedWindow::sizeChanged,
            this, &Decoration::onSizeChanged);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::nextScaleChanged,
            this, &Decoration::onNextScaleChanged);
    
    connect(decoratedClient, &KDecoration3::DecoratedWindow::widthChanged,
        this, &Decoration::onWidthChanged);
    
    connect(decoratedClient, &KDecoration3::DecoratedWindow::maximizedChanged, 
        this, &Decoration::onMaximizedChanged);
    
    connect(decoratedClient, &KDecoration3::DecoratedWindow::maximizedHorizontallyChanged,
            this, &Decoration::updateBordersCornersBlurShadow);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::maximizedVerticallyChanged,
            this, &Decoration::updateBordersCornersBlurShadow);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::shadedChanged,
            this, &Decoration::onShadedChanged);

    connect(decoratedClient, &KDecoration3::DecoratedWindow::captionChanged,
            this, &Decoration::updateWindowException);
#if HAVE_KDEC_TAG
    connect(decoratedClient, &KDecoration3::DecoratedWindow::tagChanged,
            this, &Decoration::updateWindowException);
#endif
    if (auto *owner = parent()) {
        const auto slot = metaObject()->method(metaObject()->indexOfSlot("updateWindowException()"));
        for (const char *name : {"tag", "windowRole"}) {
            const int index = owner->metaObject()->indexOfProperty(name);
            if (index < 0) continue;
            const auto property = owner->metaObject()->property(index);
            if (property.hasNotifySignal()) {
                connect(owner, property.notifySignal(), this, slot);
            }
        }
    }

    connect(decoratedClient, &KDecoration3::DecoratedWindow::activeChanged,
        this, &Decoration::updateColorAppearance);
    connect(decoratedClient, &KDecoration3::DecoratedWindow::paletteChanged,
        this, &Decoration::updateColorAppearance);

    connect(decoratedClient, &KDecoration3::DecoratedWindow::adjacentScreenEdgesChanged,
            this, &Decoration::onAdjacentScreenEdgesChanged);
    
    connect(this, &KDecoration3::Decoration::currentStateChanged,
            this, &Decoration::updateOpaqueState);

    connect(this, &KDecoration3::Decoration::bordersChanged, 
            this, &Decoration::updateTitleBar);
    
    connect(this, &KDecoration3::Decoration::bordersChanged, 
            this, &Decoration::updateButtonsGeometryDelayed);
     
    updateColors();
    updateBordersCornersBlurShadow();
    updateTitleBar();
    updateButtonsGeometryDelayed(); // avoid wrong geometry (for example Spectacle)

    connect(this, &KDecoration3::Decoration::sectionUnderMouseChanged,
            this, &Decoration::onSectionUnderMouseChanged);
    updateTitleBarHoverState();


#if HAVE_WAYLAND
    if (KWindowSystem::isPlatformWayland()) {
        auto dbus = QDBusConnection::sessionBus();
        dbus.connect(QStringLiteral("org.kde.KWin"),
                     QStringLiteral("/org/kde/KWin"),
                     QStringLiteral("org.kde.KWin.TabletModeManager"),
                     QStringLiteral("tabletModeChanged"),
                     QStringLiteral("b"),
                     this,
                     SLOT(onTabletModeChanged(bool)));
        
        auto message = QDBusMessage::createMethodCall(QStringLiteral("org.kde.KWin"),
                                                      QStringLiteral("/org/kde/KWin"),
                                                      QStringLiteral("org.freedesktop.DBus.Properties"),
                                                      QStringLiteral("Get"));
        message.setArguments({QStringLiteral("org.kde.KWin.TabletModeManager"), QStringLiteral("tabletMode")});
        auto *call = new QDBusPendingCallWatcher(dbus.asyncCall(message), this);
        connect(call, &QDBusPendingCallWatcher::finished, this, [this, call]() {
            QDBusPendingReply<QDBusVariant> reply = *call;
            if (!reply.isError() && !m_tabletModeInitialized) {
                onTabletModeChanged(reply.value().variant().toBool());
            }
            call->deleteLater();
        });
    }
#endif

    // Window Decoration KCM
    // The reconfigure signal will update active windows, but we need to hook
    // individual signals for the preview in the KCM.
    connect(settings().get(), &KDecoration3::DecorationSettings::reconfigured,
        SettingsProvider::self(), &SettingsProvider::reconfigure, Qt::UniqueConnection);
    connect(settings().get(), &KDecoration3::DecorationSettings::alphaChannelSupportedChanged,
        this, &Decoration::reconfigure);
    connect(settings().get(), &KDecoration3::DecorationSettings::borderSizeChanged, 
        this, &Decoration::updateBordersCornersBlurShadow);
    connect(settings().get(), &KDecoration3::DecorationSettings::fontChanged,
        this, &Decoration::updateBordersCornersBlurShadow);
    connect(settings().get(), &KDecoration3::DecorationSettings::spacingChanged,
        this, &Decoration::onSpacingChanged);
    connect(settings().get(), &KDecoration3::DecorationSettings::decorationButtonsLeftChanged,
        this, &Decoration::updateButtonsGeometryDelayed);
    connect(settings().get(), &KDecoration3::DecorationSettings::decorationButtonsRightChanged,
        this, &Decoration::updateButtonsGeometryDelayed);
    
    applySettings();

    if (parent()) {
        static WindowInfoService service;
        service.track(this);
    }

    return true;
}

bool Decoration::hideTitleBar() const
{
    
#if HAVE_KDEC_STYLES
    if (style() == KDecoration3::Style::Shadow) {
        return true;
    }   
#endif   
    
    if (window()->isShaded()) {
        return false;
    } 
    
    return m_internalSettings ? m_internalSettings->hideTitleBar() : false;
}

void Decoration::setInternalSettings(const QSharedPointer<InternalSettings> &settings)
{
    if (m_internalSettings == settings) {
        return;
    }
    m_internalSettings = settings;
    if (m_internalSettings) {
        connect(m_internalSettings.data(), &InternalSettings::configChanged, this, &Decoration::reconfigure, Qt::UniqueConnection);
    }
}

void Decoration::applySettings()
{
    if (!m_internalSettings) {
        return;
    }
    configureWindowState(this, m_internalSettings->rememberWindowState(),
                         m_internalSettings->rememberWindowScreen(), m_internalSettings->rememberWindowDesktop(),
                         m_internalSettings->resizeOtherTiledWindows(), m_internalSettings->useKWinPlacementForAdditionalWindows(),
                         m_internalSettings->restoreWindowTiling());
    if (m_tilingPopup) {
        m_tilingPopup->setZoneCornerRadius(m_internalSettings->cornerRadius());
        m_tilingPopup->setSquareCornersTiled(m_internalSettings->squareCornersTiled());
        m_tilingPopup->setAnimationSettings(animationsEnabled(), animationsDuration());
    }
    m_bottomCornersFlag = m_internalSettings->bottomCornerRadiusFlag();

    if (m_menuButtons) {
        m_menuButtons->setHamburgerMenu(m_internalSettings->hamburgerMenu());
        m_menuButtons->updateAppMenuModel();
        m_menuButtons->setAlwaysShow(menuAlwaysShow());
    }

    invalidateCaptionCache();
    updateColors();
    updateButtonAnimation();
    updateBordersCornersBlurShadow();
    updateTitleBar();
    updateButtonsGeometryDelayed();
    updateTitleBarHoverState();
    update();
    Q_EMIT menuPaletteSettingsChanged();
}

void Decoration::updateWindowException()
{
    auto newSettings = SettingsProvider::self()->internalSettings(this);
    if (newSettings != m_internalSettings) {
        setInternalSettings(newSettings);
        applySettings();
    } else {
        invalidateCaptionCache();
        update(titleBar());
    }
}

void Decoration::reconfigure()
{
    resetDragMove();
    setInternalSettings(SettingsProvider::self()->internalSettings(this));
    applySettings();
}

void Decoration::mousePressEvent(QMouseEvent *event)
{
    if (m_tilingPopupHoverMonitor.isActive()) closeTilingPopup();
    KDecoration3::Decoration::mousePressEvent(event);

    const QPoint pos = event->position().toPoint();

    // Determine if the click occurred on any of the button groups.
    // Menu buttons always allow dragging, while 
    // left and right groups depend on the configuration.
    const bool onMenuButtons = m_menuButtons && m_menuButtons->geometry().contains(pos);
    const bool onStandardButtons = dragFromButtonsEnabled() && (
        (m_leftButtons && m_leftButtons->geometry().contains(pos)) ||
        (m_rightButtons && m_rightButtons->geometry().contains(pos))
    );

    if (onMenuButtons || onStandardButtons) {
        const Qt::MouseButton button = event->button();

        if (button == Qt::LeftButton) {
            // Initialize window drag move and reject event so KWin handles the drag
            initDragMove(pos);
            event->setAccepted(false);
        } else if (button == Qt::MiddleButton || button == Qt::RightButton) {
            // Accept the event for Middle and Right buttons to prevent KWin 
            // from showing the window's context menu.
            event->accept();
        }
    }
}


void Decoration::hoverEnterEvent(QHoverEvent *event)
{
    KDecoration3::Decoration::hoverEnterEvent(event);
    m_lastHoverPos = event->position();
}


void Decoration::hoverMoveEvent(QHoverEvent *event)
{
    KDecoration3::Decoration::hoverMoveEvent(event);
    m_lastHoverPos = event->position();
    updateTitleBarHoverState();

    const bool dragStarted = dragMoveTick(event->position().toPoint());
    if (dragStarted) {
        cancelButtonActionsForDrag();
        return;
    }

    // The platform check has been removed, and the logic is now unified.
    // The event is forwarded from AppMenuButtonGroup::eventFilter on X11.
    if (m_menuButtons && m_menuButtons->geometry().contains(event->position())) {
        m_menuButtons->handleHoverMove(event->position());
    }
}


void Decoration::mouseReleaseEvent(QMouseEvent *event)
{
    KDecoration3::Decoration::mouseReleaseEvent(event);

    resetDragMove();
}

void Decoration::hoverLeaveEvent(QHoverEvent *event)
{
    KDecoration3::Decoration::hoverLeaveEvent(event);

    m_lastHoverPos = QPointF(-1, -1);
    if (m_menuButtons) {
        m_menuButtons->setHovered(false);
        m_menuButtons->updateShowing();
    }
    resetDragMove();
}


void Decoration::wheelEvent(QWheelEvent *event)
{
    if (!m_menuButtons || !m_menuButtons->geometry().contains(event->position())) {
        KDecoration3::Decoration::wheelEvent(event);
    }
}

void Decoration::onSectionUnderMouseChanged(const Qt::WindowFrameSection)
{
    updateTitleBarHoverState();
}

void Decoration::updateBlur()
{
    setBlurRegion(QRegion(0, 0, size().width(), size().height()));
}

void Decoration::updateBordersCornersBlurShadow()
{
    updateDecorationState();
    updateResizeBorders();
    updatePaths();
    updateOpaqueState();
    updateBlur();
    updateShadow();
}

void Decoration::updateResizeBorders()
{
    QMarginsF borders;

    if (window()->isResizeable()) {
        const qreal scale = window()->nextScale();
        const qreal spacing = settings()->largeSpacing() * (m_tabletMode ? 2 : 1);
        const qreal extender = KDecoration3::snapToPixelGrid(spacing, scale);
        const bool extendSides = m_tabletMode || hasNoBorders() || settings()->borderSize() == KDecoration3::BorderSize::NoSides;
        const bool extendBottom = m_tabletMode || hasNoBorders();
        const qreal horizontal = !window()->isMaximizedHorizontally() && extendSides ? extender : 0;
        const qreal top = window()->isMaximizedVertically() ? 0 : extender;
        const qreal bottom = !window()->isMaximizedVertically() && extendBottom ? extender : 0;
        borders = QMarginsF(horizontal, top, horizontal, bottom);
    }

    setResizeOnlyBorders(borders);
}

void Decoration::updateTitleBar()
{
    setTitleBar(titleBarRect());
    invalidateCaptionCache();
}

void Decoration::updateTitleBarHoverState()
{
    if (hideTitleBar()) {
        if (m_titleBarHoverActive) {
            m_titleBarHoverActive = false;
            if (m_menuButtons) {
                m_menuButtons->setHovered(false);
            }
        }
        return;
    }

    bool isHovered = titleBarIsHovered();

    if (showCaptionOnHover() && m_captionLimited) {
        if (!m_captionRect.contains(m_lastHoverPos)) {
            isHovered = false;
        }
    }

    if (m_titleBarHoverActive == isHovered) {
        return;
    }

    m_titleBarHoverActive = isHovered;
    if (m_menuButtons) {
        m_menuButtons->setHovered(m_titleBarHoverActive);
    }
}

void Decoration::setButtonGroupHeight(KDecoration3::DecorationButtonGroup *buttonGroup, qreal buttonHeight)
{
    forEachButton<Button>(buttonGroup, [buttonHeight](Button *button) {
        button->setHeight(buttonHeight);
    });
}

void Decoration::setButtonGroupHorzPadding(KDecoration3::DecorationButtonGroup *buttonGroup, qreal value)
{
    // Only apply horizontal padding to TextButton
    forEachButton<TextButton>(buttonGroup, [value](TextButton *button) {
        button->setHorzPadding(value);
    });
}

void Decoration::updateButtonHeight()
{
    const qreal buttonHeight = titleBarHeight();
    setButtonGroupHeight(m_leftButtons, buttonHeight);
    setButtonGroupHeight(m_rightButtons, buttonHeight);
    setButtonGroupHeight(m_menuButtons, buttonHeight);
}

void Decoration::invalidateCaptionCache() const
{
    m_captionCache.availableWidth = -1.0;
    m_captionCache.textWidth = -1.0;
}

void Decoration::updateButtonsGeometry()
{
    m_buttonGeometryUpdateTimer.stop();
    const QScopedValueRollback<bool> updatingGeometry(m_updatingButtonsGeometry, true);
    invalidateCaptionCache();
    if (m_menuButtons) {
        m_menuButtons->updateShowing();
    }

    const qreal left = leftOffset();
    const qreal right = rightOffset();
    const qreal top = topOffset();

    if (m_menuButtons) {
        setButtonGroupHorzPadding(m_menuButtons, m_internalSettings->menuButtonHorzPadding());
    }

    updateButtonHeight();

    // Left
    if (m_leftButtons) {
        m_leftButtons->setPos(QPointF(left, top));
        m_leftButtons->setSpacing(0);
    }

    // Right
    if (m_rightButtons) {
        m_rightButtons->setPos(QPointF(size().width() - right - m_rightButtons->geometry().width(), top));
        m_rightButtons->setSpacing(0);
    }

    // Menu
    if (m_menuButtons && !m_menuButtons->buttons().isEmpty()) {
        const qreal captionOffset = captionMinWidth() + settings()->smallSpacing();
        QRectF availableRect = centerRect();
        if (isMenuOnRight()) {
            availableRect.setLeft(availableRect.left() + captionOffset);
        } else {
            availableRect.setRight(availableRect.right() - captionOffset);
        }
        availableRect.translate(0, top);
        
        m_menuButtons->updateOverflow(availableRect);

        if (isMenuOnRight()) {
            const QPointF topRight = availableRect.topRight();
            m_menuButtons->setPos(QPointF(topRight.x() - m_menuButtons->visibleWidth(), topRight.y()));
        } else {
            m_menuButtons->setPos(availableRect.topLeft());
        }
        
        m_menuButtons->setSpacing(0);
    }
    
    // Round only buttons that actually reach a usable titlebar edge.
    const qreal scale = window()->nextScale();
    const qreal rightEdge = size().width() - right;
    auto updateGroupFlags = [&](KDecoration3::DecorationButtonGroup *group) {
        forEachButton<Button>(group, [&](Button *button) {
            const auto edges = button->isVisible()
                ? buttonCornerEdges(button->geometry(), left, rightEdge, scale)
                : Qt::Edges();
            button->setIsLeftmost(edges.testFlag(Qt::LeftEdge));
            button->setIsRightmost(edges.testFlag(Qt::RightEdge));
        });
    };

    updateGroupFlags(m_leftButtons);
    updateGroupFlags(m_rightButtons);
    updateGroupFlags(m_menuButtons);

    updatePaths();
    updateBlur();
    update();
}

void Decoration::updateButtonsGeometryDelayed()
{
    if (!m_buttonGeometryUpdateTimer.isActive()) {
        m_buttonGeometryUpdateTimer.start(0);
    }
}

void Decoration::setButtonGroupAnimation(KDecoration3::DecorationButtonGroup *buttonGroup, bool enabled, int duration)
{
    forEachButton<Button>(buttonGroup, [enabled, duration](Button *button) {
        button->setAnimationEnabled(enabled);
        button->setAnimationDuration(duration);
    });
}

void Decoration::updateButtonAnimation()
{
    const bool enabled = animationsEnabled();
    const int duration = animationsDuration();
    setButtonGroupAnimation(m_leftButtons, enabled, duration);
    setButtonGroupAnimation(m_rightButtons, enabled, duration);
    setButtonGroupAnimation(m_menuButtons, enabled, duration);

    // Hover Animation
    if (m_menuButtons) {
        m_menuButtons->setAnimationEnabled(enabled);
        m_menuButtons->setAnimationDuration(duration);
    }
}

void Decoration::updateShadow()
{
    Q_ASSERT_X(qApp && QThread::currentThread() == qApp->thread(),
               Q_FUNC_INFO, "The shadow cache must be accessed from the GUI thread");
    if (!m_internalSettings || m_internalSettings->hideShadow()) {
        setShadow(nullptr);
        return;
    }

    Qt::Edges excludedEdges = window()->adjacentScreenEdges();
    if (window()->isShaded()) {
        // A shaded window no longer reaches the tile's bottom edge.
        excludedEdges &= ~Qt::BottomEdge;
    }
    if (excludedEdges == (Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge)) {
        setShadow(nullptr);
        return;
    }

    const ShadowCacheKey key{
        m_internalSettings->shadowColor(),
        m_internalSettings->shadowSize(),
        m_internalSettings->shadowStrength(),
        m_cornerRadius,
        excludedEdges,
        property("visualParent").isValid(),
    };
    const auto cached = std::find_if(s_shadowCache.begin(), s_shadowCache.end(), [&key](const auto &entry) {
        return entry.key == key;
    });
    if (cached != s_shadowCache.end()) {
        s_shadowCache.splice(s_shadowCache.begin(), s_shadowCache, cached);
        setShadow(s_shadowCache.front().shadow);
        return;
    }

    auto shadow = createShadowObject(1.0, key.cornerRadius, key.excludedEdges);
    if (shadow) {
        s_shadowCache.push_front({key, shadow});
        // Retain common corner/scale variants without keeping every past setting.
        if (s_shadowCache.size() > s_shadowCacheLimit) {
            s_shadowCache.pop_back();
        }
    }
    setShadow(shadow);
}

std::shared_ptr<KDecoration3::DecorationShadow> Decoration::createShadowObject(const float strengthScale, qreal cornerRadius, Qt::Edges excludedEdges)
{
    CompositeShadowParams params = lookupShadowParams(m_internalSettings->shadowSize());
    if (params.isNone()) {
        return nullptr;
    }

    auto withOpacity = [](const QColor &color, qreal opacity) -> QColor {
        QColor c(color);
        c.setAlphaF(opacity);
        return c;
    };

    const QSize boxSize =
        BoxShadowRenderer::calculateMinimumBoxSize(params.shadow1.radius).expandedTo(BoxShadowRenderer::calculateMinimumBoxSize(params.shadow2.radius));

    BoxShadowRenderer shadowRenderer;
    shadowRenderer.setBorderRadius(cornerRadius + 0.5);
    shadowRenderer.setBoxSize(boxSize);

    const qreal strength = m_internalSettings->shadowStrength() / 255.0 * strengthScale;
    shadowRenderer.addShadow(params.shadow1.offset, params.shadow1.radius, withOpacity(m_internalSettings->shadowColor(), params.shadow1.opacity * strength));
    shadowRenderer.addShadow(params.shadow2.offset, params.shadow2.radius, withOpacity(m_internalSettings->shadowColor(), params.shadow2.opacity * strength));

    QImage shadowTexture = shadowRenderer.render();
    if (shadowTexture.isNull()) {
        return nullptr;
    }

    QPainter painter(&shadowTexture);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRect outerRect = shadowTexture.rect();

    QRect boxRect(QPoint(0, 0), boxSize);
    boxRect.moveCenter(outerRect.center());

    // Klassy adjusts the padding and derives the cutout directly from it.
    const bool preview = property("visualParent").isValid();
    constexpr int shadowOverlap = 3;
    QMargins padding(boxRect.left() - outerRect.left() - shadowOverlap - params.offset.x(),
                           boxRect.top() - outerRect.top() - shadowOverlap - params.offset.y(),
                           outerRect.right() - boxRect.right() - shadowOverlap + params.offset.x(),
                           outerRect.bottom() - boxRect.bottom() - shadowOverlap + params.offset.y());
    const QRectF innerRect = outerRect - padding;
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::black);
    painter.setCompositionMode(QPainter::CompositionMode_DestinationOut);
    painter.drawRoundedRect(innerRect, cornerRadius + 0.5, cornerRadius + 0.5);

    painter.end();

    if (preview) {
        // PreviewItem offsets only the right/bottom strip sources by one texel.
        // Their center row/column are not used by the corner tiles.
        const QImage source = shadowTexture.copy();
        if (source.isNull()) {
            return nullptr;
        }
        const QPoint center = outerRect.center();
        auto *row = reinterpret_cast<QRgb *>(shadowTexture.scanLine(center.y()));
        const auto *sourceRow = reinterpret_cast<const QRgb *>(source.constScanLine(center.y()));
        std::copy(sourceRow + center.x() + 1, sourceRow + source.width(), row + center.x());
        row[source.width() - 1] = 0;
        for (int y = center.y(); y < source.height() - 1; ++y) {
            auto *target = reinterpret_cast<QRgb *>(shadowTexture.scanLine(y));
            const auto *next = reinterpret_cast<const QRgb *>(source.constScanLine(y + 1));
            target[center.x()] = next[center.x()];
        }
        reinterpret_cast<QRgb *>(shadowTexture.scanLine(source.height() - 1))[center.x()] = 0;
    }

    QRect innerShadowRect(outerRect.center(), QSize(1, 1));
    if (excludedEdges) {
        // Clip at the window boundary, preserving the in-frame corner pixels
        // needed to join the shadow of a free, rounded edge.
        QRect croppedRect = outerRect;
        if (excludedEdges.testFlag(Qt::LeftEdge)) {
            croppedRect.setLeft(outerRect.left() + padding.left());
            padding.setLeft(0);
        }
        if (excludedEdges.testFlag(Qt::TopEdge)) {
            croppedRect.setTop(outerRect.top() + padding.top());
            padding.setTop(0);
        }
        if (excludedEdges.testFlag(Qt::RightEdge)) {
            croppedRect.setRight(outerRect.right() - padding.right());
            padding.setRight(0);
        }
        if (excludedEdges.testFlag(Qt::BottomEdge)) {
            croppedRect.setBottom(outerRect.bottom() - padding.bottom());
            padding.setBottom(0);
        }
        shadowTexture = shadowTexture.copy(croppedRect);
        if (shadowTexture.isNull()) {
            return nullptr;
        }
        innerShadowRect.translate(-croppedRect.topLeft());
    }

    auto ret = std::make_shared<KDecoration3::DecorationShadow>();
    ret->setPadding(padding);
    ret->setInnerShadowRect(innerShadowRect);
    ret->setShadow(shadowTexture);
    return ret;
}

bool Decoration::menuAlwaysShow() const
{
    if (!m_internalSettings) {
        return true;
    }
    if (m_internalSettings->hideApplicationMenu()) {
        return false;
    }
    return m_internalSettings->menuAlwaysShow();
}

bool Decoration::useSystemMenuFont() const
{
    return m_internalSettings ? m_internalSettings->useSystemMenuFont() : false;
}

bool Decoration::hamburgerMenu() const
{
    return m_internalSettings ? m_internalSettings->hamburgerMenu() : false;
}

bool Decoration::searchEnabled() const
{
    return m_internalSettings ? m_internalSettings->searchEnabled() : true;
}

bool Decoration::showDisabledActions() const
{
    return m_internalSettings ? m_internalSettings->showDisabledActions() : false;
}

bool Decoration::searchIgnoreTopLevel() const
{
    return m_internalSettings ? m_internalSettings->searchIgnoreTopLevel() : true;
}

bool Decoration::searchIgnoreSubMenus() const
{
    return m_internalSettings ? m_internalSettings->searchIgnoreSubMenus() : false;
}

bool Decoration::searchFuzzyMatching() const
{
    return m_internalSettings ? m_internalSettings->searchFuzzyMatching() : false;
}

bool Decoration::animationsEnabled() const
{
    return m_internalSettings ? m_internalSettings->animationsEnabled() : true;
}

int Decoration::animationsDuration() const
{
    return m_internalSettings ? m_internalSettings->animationsDuration() : 250;
}

bool Decoration::dragFromButtonsEnabled() const
{
    return m_internalSettings ? m_internalSettings->dragFromButtonsEnabled() : true;
}

bool Decoration::hideCaptionWhenLimitedSpace() const
{
    return m_internalSettings ? m_internalSettings->hideCaptionWhenLimitedSpace() : true;
}

bool Decoration::showCaptionOnHover() const
{
    return m_internalSettings ? m_internalSettings->showCaptionOnHover() : false;
}

qreal Decoration::buttonPadding() const
{
    const qreal baseUnit = m_tabletMode ? settings()->gridUnit() * 2 : settings()->gridUnit();
    switch (m_internalSettings->buttonSize()) {
    case InternalSettings::ButtonVeryTiny:
        return baseUnit * 0.2;
    case InternalSettings::ButtonTiny:
        return baseUnit * 0.4;
    case InternalSettings::ButtonSmall:
        return baseUnit * 0.5;
    default:
    case InternalSettings::ButtonDefault:
        return baseUnit * 0.6;
    case InternalSettings::ButtonLarge:
        return baseUnit * 0.8;
    case InternalSettings::ButtonVeryLarge:
        return baseUnit * 1.0;
    }
}

qreal Decoration::titleBarHeight() const
{
    if (hideTitleBar()) {
        return 0;
    }
    const QFontMetricsF fontMetrics(settings()->font());
    const qreal height = buttonPadding()*2 + fontMetrics.height();
    // The preview fills its client background using integer coordinates.
    // Keep its titlebar height integral so the thumbnail has no uncovered strips.
    return property("visualParent").isValid() ? qCeil(height) : height;
}

qreal Decoration::appMenuCaptionSpacing() const
{
    return settings()->largeSpacing() * 3;
}

qreal Decoration::captionMinWidth() const
{
    return settings()->largeSpacing() * 6;
}

qreal Decoration::bottomBorderSize() const {
    
#if HAVE_KDEC_STYLES   
    if (style() == KDecoration3::Style::Shadow) {
        return 0;
    }   
#endif    
    
    const qreal scale = window()->nextScale();
    const qreal pixel = KDecoration3::pixelSize(scale);
    const qreal baseSize = std::max(pixel, KDecoration3::snapToPixelGrid(settings()->smallSpacing(), scale));
    
    switch (settings()->borderSize()) {
        default:
        case KDecoration3::BorderSize::None:
            return 0;
        case KDecoration3::BorderSize::NoSides:
            return KDecoration3::snapToPixelGrid(std::max(4.0, baseSize + 5), scale);
        case KDecoration3::BorderSize::Tiny:
            return KDecoration3::snapToPixelGrid(std::max(4.0, baseSize), scale);
        case KDecoration3::BorderSize::Normal:
            return baseSize * 2;
        case KDecoration3::BorderSize::Large:
            return baseSize * 3;
        case KDecoration3::BorderSize::VeryLarge:
            return baseSize * 4;
        case KDecoration3::BorderSize::Huge:
            return baseSize * 5;
        case KDecoration3::BorderSize::VeryHuge:
            return baseSize * 6;
        case KDecoration3::BorderSize::Oversized:
            return baseSize * 10;
    }
}

qreal Decoration::sideBorderSize() const {
    switch (settings()->borderSize()) {
        case KDecoration3::BorderSize::NoSides:
            return 0;
        default:
            return bottomBorderSize();
    }
}

qreal Decoration::topBorderSize() const
{
    return bottomBorderSize();
}

bool Decoration::isLeftEdge() const {
    const auto *decoratedClient = window();
    return decoratedClient->isMaximizedHorizontally()
        || decoratedClient->adjacentScreenEdges().testFlag(Qt::LeftEdge);
}

bool Decoration::isRightEdge() const {
    const auto *decoratedClient = window();
    return decoratedClient->isMaximizedHorizontally()
        || decoratedClient->adjacentScreenEdges().testFlag(Qt::RightEdge);
}

bool Decoration::isTopEdge() const {
    const auto *decoratedClient = window();
    return decoratedClient->isMaximizedVertically()
        || decoratedClient->adjacentScreenEdges().testFlag(Qt::TopEdge);
}

bool Decoration::isBottomEdge() const {
    const auto *decoratedClient = window();
    return (decoratedClient->isMaximizedVertically()
        || decoratedClient->adjacentScreenEdges().testFlag(Qt::BottomEdge))
        && !decoratedClient->isShaded();
}

bool Decoration::isTiled() const {
    return isTopEdge() || isLeftEdge() || isBottomEdge() || isRightEdge();
}

bool Decoration::leftBorderVisible() const {
    return !isLeftEdge();
}

bool Decoration::rightBorderVisible() const {
    return !isRightEdge();
}

bool Decoration::topBorderVisible() const {
    return !isTopEdge();
}

bool Decoration::bottomBorderVisible() const {
    return !isBottomEdge();
}

bool Decoration::roundTopLeftCorners() const {
    const bool squareCornersTiled = m_internalSettings ? m_internalSettings->squareCornersTiled() : false;
    return squareCornersTiled ? (leftBorderVisible() && topBorderVisible()) : leftBorderVisible();
}

bool Decoration::roundTopRightCorners() const {
    const bool squareCornersTiled = m_internalSettings ? m_internalSettings->squareCornersTiled() : false;
    return squareCornersTiled ? (rightBorderVisible() && topBorderVisible()) : rightBorderVisible();
}

bool Decoration::titleBarIsHovered() const
{
    return sectionUnderMouse() == Qt::TitleBarArea;
}

QFont Decoration::menuFont() const
{
    return useSystemMenuFont() ? QApplication::font("QMenu") : settings()->font();
}

qreal Decoration::getMenuTextWidth(const QString &text, bool showMnemonic) const
{
    const QFontMetricsF fontMetrics(menuFont());
    const int flags = Qt::TextSingleLine | (showMnemonic ? Qt::TextShowMnemonic : Qt::TextHideMnemonic);
    // Use an unconstrained bounding rect to get the ideal width.
    const QRectF boundingRect = fontMetrics.boundingRect(QRectF(), flags, text);
    const qreal scale = window()->nextScale();
    return qCeil(boundingRect.width() * scale) / scale;
}

bool Decoration::isMenuOnRight() const
{
    const auto buttonsRight = settings()->decorationButtonsRight();
    return buttonsRight.contains(KDecoration3::DecorationButtonType::ApplicationMenu);
}

QPoint Decoration::windowPos() const
{
    if (KWindowSystem::isPlatformX11()) {
        if (const auto *p = parent()) {
            return p->property("clientGeometry").toRect().topLeft();
        }
    }    
    
    return QPoint(0, 0);
}


void Decoration::initDragMove(const QPoint pos)
{
    m_pressedPoint = pos;
}


void Decoration::resetDragMove()
{
    m_pressedPoint = QPoint();
}

bool Decoration::dragMoveTick(const QPoint pos)
{
    if (m_pressedPoint.isNull()) {
        return false;
    }
    // A popup can consume the release before the decoration receives it.
    if (!QApplication::mouseButtons().testFlag(Qt::LeftButton)) {
        resetDragMove();
        return false;
    }

    QPoint diff = pos - m_pressedPoint;
    if (diff.manhattanLength() >= QApplication::startDragDistance()) {
        resetDragMove();
        return true;
    }
    return false;
}

void Decoration::unPressAllButtons()
{
    auto forceUnpress = [](Button *b) {
        b->cancelLongPress();
        b->forceUnpress();
    };
    forEachButton<Button>(m_leftButtons, forceUnpress);
    forEachButton<Button>(m_rightButtons, forceUnpress);
    forEachButton<Button>(m_menuButtons, forceUnpress);
}

void Decoration::cancelButtonActionsForDrag()
{
    resetDragMove();
    closeTilingPopup();
    unPressAllButtons();
}

qreal Decoration::cornerRadius() const
{
    return m_cornerRadius;
}

void Decoration::paintFrameBackground(QPainter *painter, const QRectF &repaintRegion) const
{
    if (!rect().intersects(repaintRegion)) {
        return;
    }
    
    painter->save();   

    painter->fillRect(rect(), Qt::transparent); 
    
    if (!hasNoBorders()) {
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);        
        painter->setBrush(borderColor());        
        painter->drawPath(frameBackgroundPath());
    }
    
    painter->restore();
}

bool Decoration::hasNoBorders() const
{
#if HAVE_KDEC_STYLES
    if (style() == KDecoration3::Style::Shadow) {
        return true;
    }   
#endif      
    
    return settings()->borderSize() == KDecoration3::BorderSize::None;
}

QColor Decoration::borderColor() const
{
    const auto *decoratedClient = window();
    const bool isActive = decoratedClient->isActive();
    const qreal opacity = isActive
        ? m_internalSettings->activeOpacity()
        : m_internalSettings->inactiveOpacity();
    
    QColor color;
    if (m_internalSettings->useCustomBorderColors()) {
        if (isActive && m_internalSettings->activeBorderUsesAccent()) {
            color = decoratedClient->palette().color(QPalette::Active, QPalette::Highlight);
        } else {
            color = isActive
                ? m_internalSettings->activeBorderColor()
                : m_internalSettings->inactiveBorderColor();
        }
    } else {
        const auto group = isActive
            ? KDecoration3::ColorGroup::Active
            : KDecoration3::ColorGroup::Inactive;
        color = decoratedClient->color(group, KDecoration3::ColorRole::Frame);
    }
    
    color.setAlphaF(opacity);
    return color;
}

void Decoration::updateColors()
{
    const auto *decoratedClient = window();
    const auto group = decoratedClient->isActive()
        ? KDecoration3::ColorGroup::Active
        : KDecoration3::ColorGroup::Inactive;
    const qreal opacity = decoratedClient->isActive()
        ? m_internalSettings->activeOpacity()
        : m_internalSettings->inactiveOpacity();

    m_titleBarOpaqueBackgroundColor = decoratedClient->color(group, KDecoration3::ColorRole::TitleBar);
    m_titleBarBackgroundColor = m_titleBarOpaqueBackgroundColor;
    m_titleBarBackgroundColor.setAlphaF(opacity);
    m_titleBarForegroundColor = decoratedClient->color(group, KDecoration3::ColorRole::Foreground);
}

void Decoration::paintTitleBarBackground(QPainter *painter, const QRectF &repaintRegion) const
{
    if (hideTitleBar() || !m_titleBarPath.boundingRect().intersects(repaintRegion)) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(Qt::NoPen);
    const QColor background = titleBarBackgroundColor();
    if (background.alpha() < 255) {
        painter->setCompositionMode(QPainter::CompositionMode_Source);
    }
    painter->setBrush(background);

    painter->drawPath(m_titleBarPath);

    painter->restore();
}

void Decoration::paintCaption(QPainter *painter, const QRectF &repaintRegion) const
{
    // 1. Pre-checks and data gathering
    const auto *decoratedClient = window();
    const bool appMenuVisible = !m_menuButtons->buttons().isEmpty();
    const bool isWaitingForMenu = m_menuButtons->isWaitingForMenu();
    const bool menuLoadedOnce = m_menuButtons->menuLoadedOnce();
    const bool hasAppMenu = decoratedClient->hasApplicationMenu();
    const bool isTitleHidden = m_internalSettings->titleAlignment() == InternalSettings::TitleHidden;

    if (hideTitleBar() || isTitleHidden || (!menuLoadedOnce && (isWaitingForMenu || hasAppMenu))) {
        m_captionLimited = false;
        m_captionRect = QRectF();
        return;
    }

    const QFont font = settings()->font();
    const QString fullCaption = decoratedClient->caption();
    const qreal offset = topOffset();

    // 2. Baseline constrained geometry (used to determine if space is limited)
    QRectF constrainedRect = centerRect();
    if (appMenuVisible && m_menuButtons->alwaysShow()) {
        const qreal menuWidth = m_menuButtons->visibleWidth() + appMenuCaptionSpacing();
        if (isMenuOnRight()) {
            constrainedRect.setRight(constrainedRect.right() - menuWidth);
        } else {
            constrainedRect.setLeft(constrainedRect.left() + menuWidth);
        }
    }

    // 3. Cache state for interaction
    if (m_captionCache.textWidth < 0 || m_captionCache.fullCaption != fullCaption || m_captionCache.font != font) {
        m_captionCache.fullCaption = fullCaption;
        m_captionCache.font = font;
        m_captionCache.textWidth = QFontMetricsF(font).boundingRect(fullCaption).width();
        m_captionCache.availableWidth = -1.0;
    }
    const qreal textWidth = m_captionCache.textWidth;
    const bool spaceLimited = appMenuVisible && hideCaptionWhenLimitedSpace() && constrainedRect.width() < m_internalSettings->minWidthForCaption();
    const bool textElided = textWidth > constrainedRect.width();

    m_captionLimited = spaceLimited || textElided;
    m_captionRect = constrainedRect.translated(0, offset);

    // 4. Reveal logic (show caption on hover if limited)
    const bool isHovered = m_menuButtons->hovered();
    const bool revealingOnHover = showCaptionOnHover() && m_captionLimited && isHovered;

    if (spaceLimited && !revealingOnHover) {
        return;
    }

    // 5. Final drawing geometry and alignment
    QRectF availableRect = (revealingOnHover ? centerRect() : constrainedRect);
    const qreal padding = m_internalSettings->menuButtonHorzPadding();
    availableRect.adjust(padding, 0, -padding, 0);

    QRectF drawingRect;
    Qt::Alignment alignment;
    const QRectF idealRect((size().width() - textWidth) / 2.0, 0, textWidth, titleBarHeight());

    switch (m_internalSettings->titleAlignment()) {
    case InternalSettings::AlignLeft:
        drawingRect = availableRect;
        alignment = Qt::AlignLeft;
        break;
    case InternalSettings::AlignRight:
        drawingRect = availableRect;
        alignment = Qt::AlignRight;
        break;
    case InternalSettings::AlignCenter:
        drawingRect = availableRect;
        alignment = Qt::AlignCenter;
        break;
    case InternalSettings::AlignCenterFullWidth:
    default:
        if (idealRect.left() < availableRect.left()) {
            drawingRect = availableRect;
            alignment = Qt::AlignLeft;
        } else if (availableRect.right() < idealRect.right()) {
            drawingRect = availableRect;
            alignment = Qt::AlignRight;
        } else {
            drawingRect = titleBarRect();
            alignment = Qt::AlignCenter;
        }
        break;
    }

    if (drawingRect.width() <= 0) {
        return;
    }

    drawingRect.translate(0, offset);

    PixelSnapper snapper(painter);
    drawingRect = snapper.snap(drawingRect);

    if (!drawingRect.intersects(repaintRegion)) {
        return;
    }

    // 6. Painter setup and drawing
    painter->save();
    painter->setFont(font);
    painter->setPen(titleBarForegroundColor());

    // Opacity logic
    if (appMenuVisible) {
        if (!m_menuButtons->alwaysShow() || revealingOnHover) {
            painter->setOpacity(1.0 - m_menuButtons->opacity());
        }
    }

    if (m_captionCache.availableWidth != drawingRect.width() || m_captionCache.alignment != alignment) {
        m_captionCache.availableWidth = drawingRect.width();
        m_captionCache.alignment = alignment;
        m_captionCache.elidedCaption = QFontMetricsF(font).elidedText(fullCaption, Qt::ElideMiddle, drawingRect.width());
    }

    if (!m_internalSettings->useSystemAntialiasing()
        || !m_captionRenderer.draw(*painter, drawingRect, m_captionCache.elidedCaption, alignment)) {
        painter->drawText(drawingRect, alignment | Qt::TextSingleLine | Qt::AlignVCenter, m_captionCache.elidedCaption);
    }
    painter->restore();
}

void Decoration::paintButtons(QPainter *painter, const QRectF &repaintRegion) const
{
    if (hideTitleBar()) {
        return;
    }
    if (m_leftButtons) {
        m_leftButtons->paint(painter, repaintRegion);
    }
    if (m_rightButtons) {
        m_rightButtons->paint(painter, repaintRegion);
    }
    if (m_menuButtons) {
        m_menuButtons->paint(painter, repaintRegion);
    }
}

void Decoration::updateDecorationState()
{
    if (!m_internalSettings) {
        return;
    }
    const bool squareCornersTiled = m_internalSettings->squareCornersTiled();
    if (m_internalSettings->squareCorners() || (squareCornersTiled && isTiled()) || !settings()->isAlphaChannelSupported()) {
        m_cornerRadius = 0.0;
    } else {
        m_cornerRadius = KDecoration3::snapToPixelGrid(m_internalSettings->cornerRadius(), window()->nextScale());
    }
    
    const bool roundTopLeft = roundTopLeftCorners();
    const bool roundTopRight = roundTopRightCorners();

    const qreal topLeftCornerRadius = roundTopLeft ? m_cornerRadius : 0.0;
    const qreal topRightCornerRadius = roundTopRight ? m_cornerRadius : 0.0;
    const qreal bottomRightCornerRadius = (rightBorderVisible() && bottomBorderVisible()) ? m_cornerRadius : 0.0;
    const qreal bottomLeftCornerRadius = (leftBorderVisible() && bottomBorderVisible()) ? m_cornerRadius : 0.0;
    
    const auto radius = KDecoration3::BorderRadius(topLeftCornerRadius, 
                                                   topRightCornerRadius, 
                                                   m_bottomCornersFlag ? bottomRightCornerRadius : 0.0, 
                                                   m_bottomCornersFlag ? bottomLeftCornerRadius : 0.0
                                                  );
    QMarginsF borders;
    borders.setTop(titleBarHeight() + topOffset());
    borders.setLeft(leftOffset());
    borders.setRight(rightOffset());
    borders.setBottom(bottomOffset());

    KDecoration3::BorderOutline outline;
    if (m_internalSettings->outlineActive()) {
        QColor outlineColor = borderColor();
        outlineColor.setAlphaF(1.0);
        const qreal outlineThickness = std::max(KDecoration3::pixelSize(window()->nextScale()), KDecoration3::snapToPixelGrid(1, window()->nextScale()));
        outline = KDecoration3::BorderOutline(outlineThickness, outlineColor, radius);
    }

    // setState() emits nextStateChanged() even when the values are unchanged.
    const auto next = nextState();
    if (next->borders() == borders && next->borderRadius() == radius && next->borderOutline() == outline) {
        return;
    }
    setState([borders, radius, outline](KDecoration3::DecorationState *state) {
        state->setBorders(borders);
        state->setBorderRadius(radius);
        state->setBorderOutline(outline);
    });
}

void Decoration::updateOpaqueState()
{
    const auto hasOnlyRectangularTitleBar = [](const KDecoration3::DecorationState &state) {
        const auto borders = state.borders();
        return borders.top() > 0 && borders.left() == 0 && borders.right() == 0 && borders.bottom() == 0
            && state.borderRadius() == KDecoration3::BorderRadius();
    };
    const auto background = titleBarBackgroundColor();
    // KWin may not have applied the rectangular geometry yet.
    setOpaque(window()->isMaximized() && !window()->isShaded() && !hideTitleBar()
              && background.isValid() && background.alpha() == 255
              && hasOnlyRectangularTitleBar(*currentState())
              && hasOnlyRectangularTitleBar(*nextState()));
}

const QPainterPath &Decoration::frameBackgroundPath() const
{
    // Borderless decorations never need this subtraction.
    if (m_frameBackgroundPathDirty) {
        m_frameBackgroundPath = m_framePath.subtracted(m_titleBarPath);
        m_frameBackgroundPathDirty = false;
    }
    return m_frameBackgroundPath;
}

void Decoration::updatePaths()
{
    const bool titleBarHidden = hideTitleBar();
    QRectF titleBarBackgroundRect;
    if (!titleBarHidden) {
        const qreal left = leftOffset();
        const qreal top = topOffset();
        const qreal right = rightOffset();
        titleBarBackgroundRect = QRectF(left, top, size().width() - left - right, titleBarHeight() + 1);
    }

    const PathGeometry geometry{
        rect(), titleBarBackgroundRect, m_cornerRadius,
        roundTopLeftCorners(), roundTopRightCorners(),
        m_bottomCornersFlag && leftBorderVisible() && bottomBorderVisible(),
        m_bottomCornersFlag && rightBorderVisible() && bottomBorderVisible(),
        titleBarHidden
    };
    if (m_pathGeometry && *m_pathGeometry == geometry) {
        return;
    }
    m_pathGeometry = geometry;
    m_frameBackgroundPathDirty = true;

    m_framePath = DrawHelper::getRoundedPath(
        geometry.frameRect, geometry.radius, geometry.roundTopLeft, geometry.roundTopRight,
        geometry.roundBottomLeft, geometry.roundBottomRight);
    m_titleBarPath = geometry.hideTitleBar ? QPainterPath()
        : DrawHelper::getRoundedPath(geometry.titleBarRect, geometry.radius,
                                     geometry.roundTopLeft, geometry.roundTopRight, false, false);
}

void Decoration::onSizeChanged()
{
    updatePaths();
    updateBlur();
    invalidateCaptionCache();
}

void Decoration::onNextScaleChanged()
{
    updateBordersCornersBlurShadow();
    updateTitleBar();
    updateButtonsGeometry();
}

void Decoration::onWidthChanged()
{
    updateTitleBar();
    updateButtonsGeometry();
}

void Decoration::onMaximizedChanged()
{
    updateBordersCornersBlurShadow();
    updateButtonsGeometry();
    updateTitleBar();
}

void Decoration::onShadedChanged()
{
    updateBordersCornersBlurShadow();
    updateButtonsGeometry();
}

void Decoration::updateColorAppearance()
{
    updateColors();
    updateDecorationState();
    updateOpaqueState();
    update();
}

void Decoration::onAdjacentScreenEdgesChanged()
{
    updateBordersCornersBlurShadow();
    updateTitleBar();
    updateButtonsGeometry();
}

void Decoration::onSpacingChanged()
{
    updateBordersCornersBlurShadow();
    updateButtonsGeometryDelayed();
}


void Decoration::onTabletModeChanged(bool mode)
{
#if HAVE_WAYLAND
    if (KWindowSystem::isPlatformWayland()) {
        // A signal takes precedence over a late initial property reply.
        m_tabletModeInitialized = true;
        if (m_tabletMode == mode) {
            return;
        }
        m_tabletMode = mode;
        updateBordersCornersBlurShadow();
        updateTitleBar();
        updateButtonsGeometryDelayed();
        update();
        return;
    }
#endif
    Q_UNUSED(mode);
}


} // namespace Material
