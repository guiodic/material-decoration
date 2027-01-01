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
    QString desktopScope() const { return m_desktopScope; }
    int screenCount() const { return m_origins.size(); }
    QVariantMap primaryOrigin() const { return m_primaryOrigin; }
    QVariantMap origin(const QString &name) const { return m_origins.value(name).toMap(); }
    QString outputAt(const QVariantMap &origin) const { return m_origins.key(origin); }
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
    QString m_desktopScope;
    QVariantMap m_primaryOrigin;
    QVariantMap m_legacyContext;
    QVariantMap m_origins;
    bool m_changing = false;
    int m_users = 0;
};
}
