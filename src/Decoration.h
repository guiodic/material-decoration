/*
 * Copyright (C) 2025 Guido Iodice <guido[dot]iodice[at]gmail[dot]com>
 * Copyright (C) 2020 Chris Holland <zrenfire@gmail.com>
 * Copyright (C) 2018 Vlad Zagorodniy <vladzzag@gmail.com>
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

#pragma once

// own
#include "BuildConfig.h"
#include "AppMenuButtonGroup.h"
#include "InternalSettings.h"
#include "SubpixelTextRenderer.h"

// KDecoration
#include <KDecoration3/Decoration>

// Qt
#include <QHoverEvent>
#include <QMouseEvent>
#include <QRectF>
#include <QSharedPointer>
#include <QWheelEvent>
#include <memory>
#include <optional>
#include <QVariant>
#include <QPainterPath>
#include <QTimer>
#include <QElapsedTimer>

namespace KDecoration3
{
class DecorationButtonGroup;
}

namespace Material
{

class Button;
class TextButton;
class TilingPopup;
class NavigableMenu;
class MenuOverflowButton;

class Decoration : public KDecoration3::Decoration
{
    Q_OBJECT

public:
    Decoration(QObject *parent = nullptr, const QVariantList &args = QVariantList());
    ~Decoration() override;

    void paint(QPainter *painter, const QRectF &repaintRegion) override;
    bool showTilingPopup(const QRectF &anchor, bool fromHover = false);
    bool isTilingPopupVisible() const;
    NavigableMenu *createNavigableMenu(QWidget *parent = nullptr);

signals:
    void menuPaletteSettingsChanged();
    void tilingPopupVisibilityChanged(bool visible);
    void tilingPopupUnavailable(const QString &message);

public slots:
    bool init() override;
    void reconfigure();

private slots:
    void updateWindowException();
    void onTabletModeChanged(bool mode);
    void closeTilingPopup();
    void cancelButtonActionsForDrag();

protected:
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    std::unique_ptr<TilingPopup> m_tilingPopup;
    bool m_tilingPopupOpening = false;
    QTimer m_tilingPopupHoverMonitor;
    QElapsedTimer m_tilingPopupOutsideTime;

    void onSectionUnderMouseChanged(const Qt::WindowFrameSection value);
    void onSizeChanged();
    void onNextScaleChanged();
    void onWidthChanged();
    void onMaximizedChanged();
    void onShadedChanged();
    void updateColorAppearance();
    void onAdjacentScreenEdgesChanged();
    void onSpacingChanged();

private:
    QRectF titleBarRect() const;
    QRectF centerRect() const;

    QPoint windowPos() const;

    qreal bottomBorderSize() const;
    qreal sideBorderSize() const;
    qreal topBorderSize() const;
    
    bool hasNoBorders() const;

    bool isLeftEdge() const;
    bool isRightEdge() const;
    bool isTopEdge() const;
    bool isBottomEdge() const;
    bool isTiled() const;

    bool leftBorderVisible() const;
    bool rightBorderVisible() const;
    bool topBorderVisible() const;
    bool bottomBorderVisible() const;

    bool roundTopLeftCorners() const;
    bool roundTopRightCorners() const;

    qreal leftOffset() const { return leftBorderVisible() ? sideBorderSize() : 0; }
    qreal rightOffset() const { return rightBorderVisible() ? sideBorderSize() : 0; }
    qreal topOffset() const { return topBorderVisible() ? topBorderSize() : 0; }
    qreal bottomOffset() const { return bottomBorderVisible() ? bottomBorderSize() : 0; }

    void setupMenu();
    void updateBlur();
    void updateBordersCornersBlurShadow();
    void updateResizeBorders();
    void updateTitleBar();
    void updateTitleBarHoverState();

    void setButtonGroupHeight(KDecoration3::DecorationButtonGroup *buttonGroup, qreal buttonHeight);
    void setButtonGroupHorzPadding(KDecoration3::DecorationButtonGroup *buttonGroup, qreal value);

    void updateButtonHeight();
    void updateButtonsGeometry();
    void updateButtonsGeometryDelayed();
    void invalidateCaptionCache() const;
    void setButtonGroupAnimation(KDecoration3::DecorationButtonGroup *buttonGroup, bool enabled, int duration);
    void updateButtonAnimation();
    void updateShadow();
    std::shared_ptr<KDecoration3::DecorationShadow> createShadowObject(const float strengthScale, qreal cornerRadius, Qt::Edges excludedEdges);
    void updateDecorationState();
    void updateOpaqueState();
    void updatePaths();
    const QPainterPath &frameBackgroundPath() const;

    bool hideTitleBar() const;
    void setInternalSettings(const QSharedPointer<InternalSettings> &settings);
    void applySettings();

    bool menuAlwaysShow() const;
    bool useSystemMenuFont() const;
    bool hamburgerMenu() const;
    bool searchEnabled() const;
    bool showDisabledActions() const;
    bool searchIgnoreTopLevel() const;
    bool searchIgnoreSubMenus() const;
    bool searchFuzzyMatching() const;
    bool animationsEnabled() const;
    int animationsDuration() const;
    bool dragFromButtonsEnabled() const;
    bool hideCaptionWhenLimitedSpace() const;
    bool showCaptionOnHover() const;
    qreal buttonPadding() const;
    qreal titleBarHeight() const;
    qreal appMenuCaptionSpacing() const;
    qreal captionMinWidth() const;

    bool titleBarIsHovered() const;

    QFont menuFont() const;
    qreal getMenuTextWidth(const QString &text, bool showMnemonic = false) const;
    bool isMenuOnRight() const;

    void initDragMove(const QPoint pos);
    void resetDragMove();
    bool dragMoveTick(const QPoint pos);
    void unPressAllButtons();

    QColor borderColor() const;
    void updateColors();
    QColor titleBarBackgroundColor() const { return m_titleBarBackgroundColor; }
    QColor titleBarOpaqueBackgroundColor() const { return m_titleBarOpaqueBackgroundColor; }
    QColor titleBarForegroundColor() const { return m_titleBarForegroundColor; }

    void paintFrameBackground(QPainter *painter, const QRectF &repaintRegion) const;
    void paintTitleBarBackground(QPainter *painter, const QRectF &repaintRegion) const;
    void paintCaption(QPainter *painter, const QRectF &repaintRegion) const;
    void paintButtons(QPainter *painter, const QRectF &repaintRegion) const;

    qreal cornerRadius() const;

    QTimer m_buttonGeometryUpdateTimer;
    bool m_updatingButtonsGeometry = false;
    KDecoration3::DecorationButtonGroup *m_leftButtons = nullptr;
    KDecoration3::DecorationButtonGroup *m_rightButtons = nullptr;
    AppMenuButtonGroup *m_menuButtons = nullptr;

    QSharedPointer<InternalSettings> m_internalSettings;
    qreal m_cornerRadius = 0.0;
    bool m_bottomCornersFlag = true;

    QPoint m_pressedPoint;

    struct PathGeometry {
        QRectF frameRect;
        QRectF titleBarRect;
        qreal radius;
        bool roundTopLeft;
        bool roundTopRight;
        bool roundBottomLeft;
        bool roundBottomRight;
        bool hideTitleBar;

        bool operator==(const PathGeometry &) const = default;
    };
    std::optional<PathGeometry> m_pathGeometry;
    QPainterPath m_framePath;
    QPainterPath m_titleBarPath;
    mutable QPainterPath m_frameBackgroundPath;
    mutable bool m_frameBackgroundPathDirty = true;

    QColor m_titleBarBackgroundColor;
    QColor m_titleBarOpaqueBackgroundColor;
    QColor m_titleBarForegroundColor;

    mutable QRectF m_captionRect;
    mutable SubpixelTextRenderer m_captionRenderer{SubpixelTextRenderer::Role::Caption};
    mutable bool m_captionLimited = false;
    mutable struct {
        QString fullCaption;
        qreal textWidth = -1.0;
        qreal availableWidth = -1.0;
        Qt::Alignment alignment = Qt::AlignCenter;
        QString elidedCaption;
        QFont font;
    } m_captionCache;
    
    QPointF m_lastHoverPos;
    bool m_titleBarHoverActive = false;
    bool m_tabletMode = false;
    bool m_tabletModeInitialized = false;

    friend class AppMenuButtonGroup;
    friend class NavigableMenu;
    friend class Button;
    friend class AppIconButton;
    friend class AppMenuButton;
    friend class TextButton;
};

} // namespace Material
