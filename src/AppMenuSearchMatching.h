// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QString>
#include <QStringList>

class QElapsedTimer;

namespace Material::SearchMatching
{
QStringList tokenizeText(const QString &text);
bool searchExpired(const QElapsedTimer &timer);
int calculateFuzzyScore(const QString &pattern, const QStringList &queryTokens,
                        const QString &text, const QStringList &targetTokens,
                        const QElapsedTimer &searchTimer);

// Maximum token length accepted by boundedDamerauLevenshtein(); longer strings
// report "no match" (maxDistance + 1). Callers must provide three scratch row
// buffers of at least (MAX_DISTANCE_TOKEN_LENGTH + 1) ints each.
constexpr int MAX_DISTANCE_TOKEN_LENGTH = 64;
int boundedDamerauLevenshtein(const QString &s1, const QString &s2, int maxDistance, const QElapsedTimer &searchTimer,
                              int *rowBuf0, int *rowBuf1, int *rowBuf2);
}
