// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "WindowInfoDBus.h"

#include <QDBusConnection>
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

    void track(QObject *decoration)
    {
        m_decorations.insert(decoration);
        connect(decoration, &QObject::destroyed, this, [this](QObject *object) {
            m_decorations.remove(object);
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
                return {{QStringLiteral("tag"), window->property("tag").toString()}};
            }
        }
        return {};
    }

private:
    QSet<QObject *> m_decorations;
};

} // namespace Material
