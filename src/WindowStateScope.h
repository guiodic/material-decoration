// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QVariantMap>

namespace Material
{
QString windowConfigurationScope(const QObject *workspace, bool legacy = false);

// Keeps a stable topology identity while KWin updates outputs and evacuates
// windows. Snapshotting happens only on configuration changes, not on moves.
class WindowStateScope : public QObject
{
    Q_OBJECT
public:
    static WindowStateScope *self();
    QString current();
    QString legacyFor(const QString &scope, bool physical = true);
    QVariantMap origin(const QString &name) const { return m_origins.value(name).toMap(); }
    QString role(const QString &name) const { return m_roles.value(name); }
    QString nameFor(const QString &role) const { return m_roles.key(role); }
    void retain();
    void release();

signals:
    void scopeChanged(const QString &scope);
    void snapshotRequested(const QString &scope, const QVariantMap &outputOrigins);

private slots:
    void orderChanged();
    void changing();
    void changed();

private:
    explicit WindowStateScope(QObject *parent);
    void attach();
    void watchOutputs();
    QPointer<QObject> m_wrapper;
    QPointer<QObject> m_workspace;
    QSet<QObject *> m_watched;
    QString m_scope;
    QString m_legacyScope;
    QString m_connectorScope;
    QVariantMap m_legacyContext;
    QMap<QString, QString> m_roles;
    QVariantMap m_origins;
    bool m_changing = false;
    int m_users = 0;
};
}
