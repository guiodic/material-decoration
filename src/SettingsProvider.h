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

#pragma once

#include "ExceptionList.h"
#include "InternalSettings.h"

#include <QHash>
#include <QFileSystemWatcher>
#include <QObject>
#include <QSharedPointer>

namespace Material
{

class Decoration;

class SettingsProvider : public QObject
{
    Q_OBJECT

public:
    static SettingsProvider *self();

    SettingsProvider();
    ~SettingsProvider() override = default;

    InternalSettingsPtr internalSettings(Decoration *decoration);
    InternalSettingsPtr internalSettings(const QString &windowClass, const QString &caption = QString(),
                                         const QString &tagOrRole = QString());

    InternalSettingsPtr createMergedSettings(const InternalSettingsPtr &defaultSettings,
                                              const InternalSettingsPtr &exceptionSettings);

    void clearCache();
    bool rememberWindowPositionsEnabled() const { return m_rememberWindowPositionsEnabled; }

public slots:
    void reconfigure();

signals:
    void configChanged();

private:
    struct CompiledException {
        InternalSettingsPtr mergedSettings;
        QString pattern;
        QString tagOrRole;
        ExceptionType type = ExceptionType::WindowTitle;
        MatchingMode matchingMode = MatchingMode::ExactMatch;
        bool enabled = true;
    };

    QFileSystemWatcher m_kwinConfigWatcher;
    bool m_rememberWindowPositionsEnabled = false;
    InternalSettingsPtr m_defaultSettings;
    ExceptionList m_exceptions;
    QList<CompiledException> m_compiledExceptions;
    QHash<QString, InternalSettingsPtr> m_cache;
    bool m_hasTagOrRoleExceptions = false;
    bool m_hasWindowTitleExceptions = false;
};

} // namespace Material
