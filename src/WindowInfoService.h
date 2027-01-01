// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "WindowInfoDBus.h"
#include "WindowTag.h"

#include <QDBusConnection>
#include <QObject>
#include <QSet>
#include <QUuid>
#include <QVariantMap>

namespace Material
{

// KWin already owns org.kde.KWin on the session bus. Export only the lookup.
class WindowInfoService : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.github.guiodic.MaterialDecoration")

public:
    WindowInfoService()
    {
        QDBusConnection::sessionBus().registerObject(WindowInfoDBus::path, this, QDBusConnection::ExportScriptableSlots);
    }

    void track(KDecoration3::Decoration *decoration)
    {
        m_decorations.insert(decoration);
        connect(decoration, &QObject::destroyed, this, [this, decoration] {
            m_decorations.remove(decoration);
        });
    }

public Q_SLOTS:
    Q_SCRIPTABLE QVariantMap windowInfo(const QString &uuid) const
    {
        const QUuid id(uuid);
        if (id.isNull()) {
            return {};
        }
        // Read live properties only on explicit detection, including late tags.
        for (const auto *decoration : m_decorations) {
            const auto *window = decoration->parent();
            if (window && window->property("internalId").toUuid() == id) {
                return {{QStringLiteral("tag"), windowTag(decoration)}};
            }
        }
        return {};
    }

private:
    QSet<KDecoration3::Decoration *> m_decorations;
};

} // namespace Material
