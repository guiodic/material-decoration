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

#include "DetectDialog.h"
#include "../WindowInfoDBus.h"

#include <KLocalizedString>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDialogButtonBox>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSpinBox>
#include <QTimer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QUuid>
#include <QVariantMap>

namespace Material
{

DetectDialog::DetectDialog(bool matchClass, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(i18n("Detect Window Properties"));
    setMinimumWidth(fontMetrics().averageCharWidth() * 40);

    auto layout = new QVBoxLayout(this);

    m_statusLabel = new QLabel(i18n("Click 'Detect' and then click on the target window to capture its properties."), this);
    m_statusLabel->setTextFormat(Qt::PlainText);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setObjectName(QStringLiteral("detectionStatus"));
    m_results = new QWidget(this);
    auto *resultsLayout = new QVBoxLayout(m_results);
    resultsLayout->setContentsMargins(0, 0, 0, 0);
    resultsLayout->setSpacing(fontMetrics().lineSpacing() / 2);
    const auto addField = [this, resultsLayout](const QString &name) {
        auto *field = new QVBoxLayout;
        field->setSpacing(2);
        auto *heading = new QLabel(name, m_results);
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        field->addWidget(heading);

        auto *value = new QLabel(m_results);
        value->setAccessibleName(name);
        value->setTextFormat(Qt::PlainText);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        value->setWordWrap(true);
        field->addWidget(value);
        resultsLayout->addLayout(field);
        return value;
    };
    m_classValue = addField(i18n("Window Class"));
    m_titleValue = addField(i18n("Window Title"));
    m_results->hide();
    layout->addWidget(m_results);
    layout->addWidget(m_statusLabel);

    if (matchClass) {
        m_useTagOrRole = new QCheckBox(this);
        m_useTagOrRole->hide();
        layout->addWidget(m_useTagOrRole);
    }

    auto *delayRow = new QHBoxLayout;
    auto *delayLabel = new QLabel(i18n("Detection delay (seconds)"), this);
    m_delay = new QSpinBox(this);
    m_delay->setRange(0, 60);
    delayLabel->setBuddy(m_delay);
    delayRow->addWidget(delayLabel);
    delayRow->addStretch();
    delayRow->addWidget(m_delay);
    layout->addLayout(delayRow);

    m_countdown = new QTimer(this);
    m_countdown->setTimerType(Qt::PreciseTimer);
    connect(m_countdown, &QTimer::timeout, this, &DetectDialog::advanceCountdown);
    connect(this, &QDialog::finished, this, [this] {
        if (m_countdown->isActive()) {
            m_countdown->stop();
            setDetecting(false);
            m_statusLabel->setText(i18n("Click 'Detect' and then click on the target window to capture its properties."));
        }
    });

    m_detectButton = new QPushButton(i18n("Detect"), this);
    layout->addWidget(m_detectButton);
    m_detectButton->setFocus();

    auto buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_okButton = buttonBox->button(QDialogButtonBox::Ok);
    m_okButton->setEnabled(false);
    layout->addWidget(buttonBox);

    connect(m_detectButton, &QPushButton::clicked, this, &DetectDialog::detectWindow);
    connect(buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

std::optional<QString> DetectDialog::selectedTagOrRole() const
{
    if (m_tagLookupFailed) {
        return std::nullopt;
    }
    return m_useTagOrRole && m_useTagOrRole->isChecked() ? m_tagOrRole : QString();
}

void DetectDialog::detectWindow()
{
    if (m_useTagOrRole) {
        m_useTagOrRole->setChecked(false);
        m_useTagOrRole->hide();
    }
    m_results->hide();
    m_statusLabel->show();
    m_okButton->setEnabled(false);
    m_tagOrRole.clear();
    m_tagLookupFailed = false;
    setDetecting(true);
    m_remaining = m_delay->value();
    if (m_remaining > 0) m_countdown->start(1000);
    advanceCountdown();
}

void DetectDialog::setDetecting(bool active)
{
    m_detectButton->setEnabled(!active);
    m_delay->setEnabled(!active);
}

void DetectDialog::advanceCountdown()
{
    if (m_remaining > 0) {
        m_statusLabel->setText(i18n("Window selection starts in %1 s…", m_remaining));
        --m_remaining;
        return;
    }
    m_countdown->stop();
    queryWindowInfo();
}

void DetectDialog::queryWindowInfo()
{
    m_statusLabel->setText(i18n("Querying KWin for window information..."));

    QDBusMessage message = QDBusMessage::createMethodCall(
        QStringLiteral("org.kde.KWin"),
        QStringLiteral("/KWin"),
        QStringLiteral("org.kde.KWin"),
        QStringLiteral("queryWindowInfo"));

    auto watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        watcher->deleteLater();
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        if (reply.isError()) {
            setDetecting(false);
            m_statusLabel->setText(i18n("Failed to detect window info: %1", reply.error().message()));
            return;
        }

        const auto info = reply.value();
        if (info.isEmpty()) {
            setDetecting(false);
            m_statusLabel->setText(i18n("No window was detected. Try again."));
            return;
        }
        m_windowClass = info.value(QStringLiteral("resourceClass")).toString();
        if (m_windowClass.isEmpty()) {
            m_windowClass = info.value(QStringLiteral("resourceName")).toString();
        }
        m_caption = info.value(QStringLiteral("caption")).toString();
        m_tagOrRole = info.value(QStringLiteral("tag")).toString();
        if (m_tagOrRole.isEmpty()) {
            m_tagOrRole = info.value(QStringLiteral("role")).toString();
        }

        const auto uuid = info.value(QStringLiteral("uuid")).toUuid();
        if (uuid.isNull()) {
            finishUnavailableLookup();
            return;
        }

        auto request = QDBusMessage::createMethodCall(QStringLiteral("org.kde.KWin"), WindowInfoDBus::path,
                                                      WindowInfoDBus::interfaceName, QStringLiteral("windowInfo"));
        request << uuid.toString();
        auto *lookup = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(request, 1500), this);
        connect(lookup, &QDBusPendingCallWatcher::finished, this, [this, lookup] {
            lookup->deleteLater();
            const QDBusPendingReply<QVariantMap> result = *lookup;
            if (result.isError()) {
                finishUnavailableLookup();
            } else if (result.value().isEmpty()) {
                m_tagLookupFailed = m_tagOrRole.isEmpty();
                finishDetection(i18n("Material is not decorating this window. The rule only applies when Material decorates it."));
            } else if (!result.value().contains(QStringLiteral("tag"))) {
                finishUnavailableLookup();
            } else {
                if (m_tagOrRole.isEmpty()) {
                    m_tagOrRole = result.value().value(QStringLiteral("tag")).toString();
                }
                finishDetection();
            }
        });
    });
}

void DetectDialog::finishUnavailableLookup()
{
    m_tagLookupFailed = m_useTagOrRole && m_tagOrRole.isEmpty();
    finishDetection(m_tagLookupFailed ? i18n("Material could not check the window tag. You can enter it manually.") : QString());
}

void DetectDialog::finishDetection(const QString &notice)
{
    if (m_useTagOrRole && !m_tagOrRole.isEmpty()) {
        m_useTagOrRole->setText(i18n("Also match tag or role: %1", QString(m_tagOrRole).replace(u'&', QStringLiteral("&&"))));
        m_useTagOrRole->show();
    }
    m_classValue->setText(m_windowClass.isEmpty() ? i18n("(unavailable)") : m_windowClass);
    m_titleValue->setText(m_caption.isEmpty() ? i18n("(unavailable)") : m_caption);
    m_results->show();
    m_statusLabel->setText(notice);
    m_statusLabel->setVisible(!notice.isEmpty());
    adjustSize();
    setDetecting(false);
    m_okButton->setEnabled(m_useTagOrRole ? !m_windowClass.isEmpty() : !m_caption.isEmpty());
}

} // namespace Material
