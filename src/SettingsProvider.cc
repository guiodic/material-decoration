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

#include "SettingsProvider.h"
#include "Decoration.h"

#include <KDecoration3/DecoratedWindow>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QStringList>
#include <QFileInfo>
#include <QStandardPaths>

namespace Material
{

static bool rememberWindowPositionsEnabledInConfig()
{
    auto config = KSharedConfig::openConfig(QStringLiteral("kwinrc"));
    config->reparseConfiguration();
    return config->group(QStringLiteral("Plugins")).readEntry("rememberwindowpositionsEnabled", false);
}

SettingsProvider *SettingsProvider::self()
{
    static SettingsProvider s_self;
    return &s_self;
}

SettingsProvider::SettingsProvider()
{
    reconfigure();

    // The KWin Scripts KCM starts scripts directly, without reconfiguring decorations.
    // Watch kwinrc and re-arm its file watch after KConfig's atomic replacement.
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString path = directory + QStringLiteral("/kwinrc");
    m_kwinConfigWatcher.addPath(directory);
    if (QFileInfo::exists(path)) m_kwinConfigWatcher.addPath(path);
    const auto changed = [this, path](const QString &changedPath) {
        if (changedPath != path && m_kwinConfigWatcher.files().contains(path)) return;
        if (!m_kwinConfigWatcher.files().contains(path) && QFileInfo::exists(path)) m_kwinConfigWatcher.addPath(path);
        if (rememberWindowPositionsEnabledInConfig() != m_rememberWindowPositionsEnabled) reconfigure();
    };
    connect(&m_kwinConfigWatcher, &QFileSystemWatcher::fileChanged, this, changed);
    connect(&m_kwinConfigWatcher, &QFileSystemWatcher::directoryChanged, this, changed);

    QDBusConnection::sessionBus().connect(
        QString(),
        QStringLiteral("/KGlobalSettings"),
        QStringLiteral("org.kde.KGlobalSettings"),
        QStringLiteral("notifyChange"),
        this,
        SLOT(reconfigure()));
}

void SettingsProvider::reconfigure()
{
    m_defaultSettings = InternalSettingsPtr::create();
    m_defaultSettings->load();
    m_rememberWindowPositionsEnabled = rememberWindowPositionsEnabledInConfig();
    if (m_rememberWindowPositionsEnabled) m_defaultSettings->setRememberWindowState(false);

    auto config = KSharedConfig::openConfig(QStringLiteral("kdecoration_materialrc"));
    config->reparseConfiguration();
    m_exceptions.readConfig(config);

    m_compiledExceptions.clear();
    m_compiledExceptions.reserve(m_exceptions.exceptions().size());
    m_cache.clear();
    m_hasTagOrRoleExceptions = false;
    m_hasWindowTitleExceptions = false;

    for (const auto &exceptionSettings : m_exceptions.exceptions()) {
        if (!exceptionSettings->enabled()) {
            continue;
        }

        CompiledException compiled;
        compiled.type = static_cast<ExceptionType>(exceptionSettings->exceptionType());
        compiled.matchingMode = static_cast<MatchingMode>(exceptionSettings->matchingMode());
        compiled.pattern = exceptionSettings->exceptionPattern().trimmed();
        compiled.enabled = exceptionSettings->enabled();

        if (compiled.pattern.isEmpty()) {
            continue;
        }

        if (compiled.type == ExceptionType::WindowTitle) {
            m_hasWindowTitleExceptions = true;
        } else if (compiled.type == ExceptionType::WindowClass) {
            compiled.tagOrRole = exceptionSettings->exceptionTagOrRole();
            if (!compiled.tagOrRole.isEmpty()) {
                m_hasTagOrRoleExceptions = true;
            }
        }

        compiled.mergedSettings = createMergedSettings(m_defaultSettings, exceptionSettings);
        m_compiledExceptions.append(compiled);
    }

    emit configChanged();
}

void SettingsProvider::clearCache()
{
    m_cache.clear();
}

InternalSettingsPtr SettingsProvider::createMergedSettings(const InternalSettingsPtr &defaultSettings,
                                                             const InternalSettingsPtr &exceptionSettings)
{
    InternalSettingsPtr merged = InternalSettingsPtr::create();
    copyInternalSettings(defaultSettings, merged);

    const int mask = exceptionSettings->mask();

    if (mask & ExceptionMask::HideTitleBar) {
        merged->setHideTitleBar(exceptionSettings->hideTitleBar());
    }

    if (mask & ExceptionMask::HideApplicationMenu) {
        merged->setHideApplicationMenu(exceptionSettings->hideApplicationMenu());
        if (exceptionSettings->hideApplicationMenu()) {
            merged->setMenuAlwaysShow(false);
        }
    }

    if (mask & ExceptionMask::HamburgerMenu) {
        merged->setHamburgerMenu(exceptionSettings->hamburgerMenu());
    }

    if (mask & ExceptionMask::HideShadow) {
        merged->setHideShadow(exceptionSettings->hideShadow());
        if (exceptionSettings->hideShadow()) {
            merged->setShadowSize(InternalSettings::ShadowNone);
        }
    }

    if (mask & ExceptionMask::SquareCorners) {
        merged->setSquareCorners(exceptionSettings->squareCorners());
        if (exceptionSettings->squareCorners()) {
            merged->setCornerRadius(0);
        }
    }

    if (mask & ExceptionMask::OutlineActive) {
        merged->setOutlineActive(exceptionSettings->outlineActive());
    }

    if (mask & ExceptionMask::MenusFollowDecorationColors) {
        merged->setMenusFollowDecorationColors(exceptionSettings->menusFollowDecorationColors());
    }
    if (mask & ExceptionMask::RestoreWindowTiling) {
        merged->setRestoreWindowTiling(exceptionSettings->restoreWindowTiling());
    }
    if (mask & ExceptionMask::ExcludeWindowPosition) {
        merged->setRememberWindowState(defaultSettings->rememberWindowState() && !exceptionSettings->excludeWindowPosition());
    }

    return merged;
}

InternalSettingsPtr SettingsProvider::internalSettings(Decoration *decoration)
{
    if (!decoration || !decoration->window()) {
        return m_defaultSettings;
    }

    QString tagOrRole;
    const auto *owner = decoration->parent();
    if (m_hasTagOrRoleExceptions && owner) {
        tagOrRole = owner->property("tag").toString();
        if (tagOrRole.isEmpty()) {
            tagOrRole = owner->property("windowRole").toString();
        }
    }
    return internalSettings(decoration->window()->windowClass(), decoration->window()->caption(), tagOrRole);
}

InternalSettingsPtr SettingsProvider::internalSettings(const QString &windowClass, const QString &caption, const QString &tagOrRole)
{
    if (m_compiledExceptions.isEmpty()) {
        return m_defaultSettings;
    }

    QString cacheKey = m_hasWindowTitleExceptions
        ? (QString::number(windowClass.size()) + u':' + windowClass + caption)
        : windowClass;
    if (m_hasTagOrRoleExceptions) {
        cacheKey = QString::number(tagOrRole.size()) + u':' + tagOrRole + cacheKey;
    }

    auto it = m_cache.constFind(cacheKey);
    if (it != m_cache.constEnd()) {
        return it.value();
    }

    InternalSettingsPtr matchedSettings = m_defaultSettings;

    QStringList windowClassComponents;
    bool windowClassSplit = false;

    for (const auto &compiled : m_compiledExceptions) {
        if (!compiled.enabled || compiled.pattern.isEmpty()) {
            continue;
        }

        const QString &valueToMatch = (compiled.type == ExceptionType::WindowTitle) ? caption : windowClass;
        bool matches = false;

        if (compiled.matchingMode == MatchingMode::ExactMatch) {
            if (valueToMatch.compare(compiled.pattern, Qt::CaseInsensitive) == 0) {
                matches = true;
            } else if (compiled.type == ExceptionType::WindowClass) { // Window Class component match
                if (!windowClassSplit) {
                    qsizetype componentStart = 0;
                    for (qsizetype i = 0; i <= windowClass.size(); ++i) {
                        if (i == windowClass.size() || windowClass.at(i).isSpace() || windowClass.at(i).isNull()) {
                            if (i > componentStart) {
                                windowClassComponents.append(windowClass.mid(componentStart, i - componentStart));
                            }
                            componentStart = i + 1;
                        }
                    }
                    windowClassSplit = true;
                }
                for (const QString &comp : windowClassComponents) {
                    if (comp.compare(compiled.pattern, Qt::CaseInsensitive) == 0) {
                        matches = true;
                        break;
                    }
                }
            }
        } else if (compiled.matchingMode == MatchingMode::SubstringMatch) {
            matches = valueToMatch.contains(compiled.pattern, Qt::CaseInsensitive);
        }

        if (matches && (compiled.tagOrRole.isEmpty() || compiled.tagOrRole == tagOrRole)) {
            matchedSettings = compiled.mergedSettings;
            break;
        }
    }

    if (m_cache.size() >= 1024) {
        m_cache.clear();
    }
    m_cache.insert(cacheKey, matchedSettings);

    return matchedSettings;
}

} // namespace Material
