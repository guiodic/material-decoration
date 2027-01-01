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

#include <QDialog>
#include <QString>
#include <optional>

class QCheckBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

namespace Material
{

class DetectDialog : public QDialog
{
    Q_OBJECT

public:
    DetectDialog(bool matchClass, QWidget *parent);
    std::optional<QString> selectedTagOrRole() const;
    ~DetectDialog() override = default;

    QString windowClass() const { return m_windowClass; }
    QString caption() const { return m_caption; }

private slots:
    void detectWindow();

private:
    void advanceCountdown();
    void queryWindowInfo();
    void setDetecting(bool active);
    void finishUnavailableLookup();
    void finishDetection(const QString &notice = QString());
    QPushButton *m_okButton = nullptr;
    QCheckBox *m_useTagOrRole = nullptr;
    QString m_tagOrRole;
    bool m_tagLookupFailed = false;
    QWidget *m_results = nullptr;
    QLabel *m_classValue = nullptr;
    QLabel *m_titleValue = nullptr;
    QLabel *m_statusLabel = nullptr;
    QSpinBox *m_delay = nullptr;
    QTimer *m_countdown = nullptr;
    int m_remaining = 0;
    QPushButton *m_detectButton = nullptr;

    QString m_windowClass;
    QString m_caption;
};

} // namespace Material
