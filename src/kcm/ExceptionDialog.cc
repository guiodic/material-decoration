/*
 * Copyright (C) 2026 Guido Iodice <guido[dot]iodice[at]gmail[dot]com>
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

#include "ExceptionDialog.h"
#include "DetectDialog.h"

#include <KLocalizedString>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace Material
{

ExceptionDialog::ExceptionDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(i18n("Window Exception Settings"));

    auto mainLayout = new QVBoxLayout(this);

    // Matching Criteria Group
    auto criteriaGroup = new QGroupBox(i18n("Window Identification"), this);
    auto criteriaLayout = new QFormLayout(criteriaGroup);

    m_patternLineEdit = new QLineEdit(this);
    m_patternLineEdit->setToolTip(i18n("Enter the text to match against the window title or class.\nUse Detect Window Properties to capture it from an open window."));
    m_detectButton = new QPushButton(i18n("Detect Window Properties..."), this);

    auto patternLayout = new QHBoxLayout();
    patternLayout->addWidget(m_patternLineEdit);
    patternLayout->addWidget(m_detectButton);

    criteriaLayout->addRow(i18n("Window Property / Pattern:"), patternLayout);

    m_exceptionTypeCombo = new QComboBox(this);
    m_exceptionTypeCombo->setToolTip(i18n("The title is the text shown in\nthe title bar and may change.\nThe class identifies the application."));
    m_exceptionTypeCombo->addItems({i18n("Window Title"), i18n("Window Class")});
    m_exceptionTypeCombo->setCurrentIndex(1); // Window Class default
    criteriaLayout->addRow(i18n("Match against:"), m_exceptionTypeCombo);

    m_tagOrRole = new QLineEdit(this);
    m_tagOrRole->setPlaceholderText(i18n("Optional"));
    m_tagOrRole->setToolTip(i18n("Enter the Wayland tag or the X11/XWayland window role. This field always requires an exact, case-sensitive match. Leave it empty to match any window of the class."));
    criteriaLayout->addRow(i18n("Window tag or role:"), m_tagOrRole);
    connect(m_exceptionTypeCombo, &QComboBox::currentIndexChanged, this, [this, criteriaLayout](int index) {
        criteriaLayout->setRowVisible(m_tagOrRole, index == static_cast<int>(ExceptionType::WindowClass));
    });

    m_matchingModeCombo = new QComboBox(this);
    m_matchingModeCombo->setToolTip(i18n("Exact Match requires the whole value.\nSubstring Match finds the text anywhere within it.\nMatching is case-insensitive and does not use regular expressions."));
    m_matchingModeCombo->addItems({i18n("Exact Match"), i18n("Substring Match")});
    criteriaLayout->addRow(i18n("Matching mode:"), m_matchingModeCombo);

    mainLayout->addWidget(criteriaGroup);

    // Overrides / Options Group
    auto optionsGroup = new QGroupBox(i18n("Window Options"), this);
    auto optionsLayout = new QVBoxLayout(optionsGroup);

    m_hideTitleBarCheckBox = new QCheckBox(i18n("Hide window title bar"), this);
    m_hideApplicationMenuCheckBox = new QCheckBox(i18n("Show the window title and hide the menu"), this);
    m_hamburgerMenuCheckBox = new QCheckBox(i18n("Show menu as hamburger"), this);
    m_hamburgerMenuCheckBox->setToolTip(i18n("Collects the application menu in one button instead of\nshowing separate top-level menu buttons in the title bar."));
    m_hideShadowCheckBox = new QCheckBox(i18n("Don't draw window shadow"), this);
    m_squareCornersCheckBox = new QCheckBox(i18n("Don't round window corners"), this);
    m_outlineActiveCheckBox = new QCheckBox(i18n("Paint a thin line around the window"), this);
    m_outlineActiveCheckBox->setToolTip(i18n("Draws a thin line around the window\nusing the active or inactive border color.\nThe outline stays opaque even when the decoration is transparent."));
    m_excludeWindowPositionCheckBox = new QCheckBox(i18n("Do not remember window position"), this);
    m_excludeWindowPositionCheckBox->setToolTip(i18n("Excludes matching windows from saving and restoring their\nposition, even when enabled in the global settings."));

    optionsLayout->addWidget(m_hideTitleBarCheckBox);
    optionsLayout->addWidget(m_hideApplicationMenuCheckBox);
    optionsLayout->addWidget(m_hamburgerMenuCheckBox);
    optionsLayout->addWidget(m_hideShadowCheckBox);
    optionsLayout->addWidget(m_squareCornersCheckBox);
    optionsLayout->addWidget(m_outlineActiveCheckBox);
    optionsLayout->addWidget(m_excludeWindowPositionCheckBox);

    auto menuColorsLayout = new QFormLayout();
    m_menuColorsCombo = new QComboBox(this);
    m_menuColorsCombo->setToolTip(i18n("Overrides whether menus follow decoration colors for matching windows.\nUse global setting keeps the general preference."));
    m_menuColorsCombo->addItems({i18n("Use global setting"), i18n("Enabled"), i18n("Disabled")});
    menuColorsLayout->addRow(i18n("Menus follow decoration colors"), m_menuColorsCombo);
    m_restoreWindowTilingCombo = new QComboBox(this);
    m_restoreWindowTilingCombo->addItems({i18n("Use global setting"), i18n("Enabled"), i18n("Disabled")});
    menuColorsLayout->addRow(i18n("Restore snapped window state"), m_restoreWindowTilingCombo);
    optionsLayout->addLayout(menuColorsLayout);

    mainLayout->addWidget(optionsGroup);

    auto buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mainLayout->addWidget(buttonBox);

    connect(m_detectButton, &QPushButton::clicked, this, &ExceptionDialog::onDetectClicked);
    connect(m_hideTitleBarCheckBox, &QCheckBox::toggled, this, &ExceptionDialog::onHideTitleBarToggled);
    connect(buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void ExceptionDialog::accept()
{
    if (m_patternLineEdit->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, i18n("Warning"), i18n("Pattern cannot be empty."));
        return;
    }

    QDialog::accept();
}

void ExceptionDialog::onHideTitleBarToggled(bool checked)
{
    m_hideApplicationMenuCheckBox->setEnabled(!checked);
    m_hamburgerMenuCheckBox->setEnabled(!checked);
}

void ExceptionDialog::onDetectClicked()
{
    DetectDialog dialog(m_exceptionTypeCombo->currentIndex() == static_cast<int>(ExceptionType::WindowClass), this);
    if (dialog.exec() == QDialog::Accepted) {
        QString text;
        if (m_exceptionTypeCombo->currentIndex() == 1) { // Window Class
            text = dialog.windowClass();
            if (!dialog.selectedTagOrRole().isEmpty()) {
                m_tagOrRole->setText(dialog.selectedTagOrRole());
            }
        } else { // Window Title
            text = dialog.caption();
        }

        if (!text.isEmpty()) {
            m_patternLineEdit->setText(text);
        }
    }
}

void ExceptionDialog::setException(const InternalSettingsPtr &exception)
{
    if (!exception) {
        return;
    }

    m_tagOrRole->setText(exception->exceptionTagOrRole());
    m_patternLineEdit->setText(exception->exceptionPattern());
    const int typeIndex = qBound(0, exception->exceptionType(), m_exceptionTypeCombo->count() - 1);
    m_exceptionTypeCombo->setCurrentIndex(typeIndex);
    const int modeIndex = qBound(0, exception->matchingMode(), m_matchingModeCombo->count() - 1);
    m_matchingModeCombo->setCurrentIndex(modeIndex);

    m_hideTitleBarCheckBox->setChecked(exception->hideTitleBar());
    m_hideApplicationMenuCheckBox->setChecked(exception->hideApplicationMenu());
    m_hamburgerMenuCheckBox->setChecked(exception->hamburgerMenu());
    m_hideShadowCheckBox->setChecked(exception->hideShadow());
    m_squareCornersCheckBox->setChecked(exception->squareCorners());
    m_outlineActiveCheckBox->setChecked(exception->outlineActive());
    m_excludeWindowPositionCheckBox->setChecked((exception->mask() & ExceptionMask::ExcludeWindowPosition) && exception->excludeWindowPosition());
    m_menuColorsCombo->setCurrentIndex((exception->mask() & ExceptionMask::MenusFollowDecorationColors)
        ? (exception->menusFollowDecorationColors() ? 1 : 2) : 0);

    m_restoreWindowTilingCombo->setCurrentIndex((exception->mask() & ExceptionMask::RestoreWindowTiling)
        ? (exception->restoreWindowTiling() ? 1 : 2) : 0);
    onHideTitleBarToggled(exception->hideTitleBar());
}

void ExceptionDialog::applyToException(InternalSettingsPtr &exception)
{
    if (!exception) {
        exception = InternalSettingsPtr::create();
    }

    exception->setExceptionPattern(m_patternLineEdit->text().trimmed());
    exception->setExceptionType(m_exceptionTypeCombo->currentIndex());
    exception->setExceptionTagOrRole(exception->exceptionType() == static_cast<int>(ExceptionType::WindowClass)
                                         ? m_tagOrRole->text().trimmed() : QString());
    exception->setMatchingMode(m_matchingModeCombo->currentIndex());

    int mask = ExceptionMask::HideTitleBar |
               ExceptionMask::HideApplicationMenu |
               ExceptionMask::HamburgerMenu |
               ExceptionMask::HideShadow |
               ExceptionMask::SquareCorners |
               ExceptionMask::OutlineActive |
               ExceptionMask::ExcludeWindowPosition;

    exception->setHideTitleBar(m_hideTitleBarCheckBox->isChecked());
    exception->setHideApplicationMenu(m_hideApplicationMenuCheckBox->isChecked());
    exception->setHamburgerMenu(m_hamburgerMenuCheckBox->isChecked());
    exception->setHideShadow(m_hideShadowCheckBox->isChecked());
    exception->setSquareCorners(m_squareCornersCheckBox->isChecked());
    exception->setOutlineActive(m_outlineActiveCheckBox->isChecked());
    exception->setExcludeWindowPosition(m_excludeWindowPositionCheckBox->isChecked());

    if (m_menuColorsCombo->currentIndex() != 0) {
        mask |= ExceptionMask::MenusFollowDecorationColors;
    }
    exception->setMenusFollowDecorationColors(m_menuColorsCombo->currentIndex() == 1);
    if (m_restoreWindowTilingCombo->currentIndex() != 0) mask |= ExceptionMask::RestoreWindowTiling;
    exception->setRestoreWindowTiling(m_restoreWindowTilingCombo->currentIndex() == 1);
    exception->setMask(mask);
}

} // namespace Material
