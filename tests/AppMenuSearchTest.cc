// SPDX-License-Identifier: GPL-2.0-or-later
#include "AppMenuSearchMatching.h"

#include <QElapsedTimer>
#include <QTest>

namespace Matching = Material::SearchMatching;

class AppMenuSearchTest : public QObject
{
    Q_OBJECT
private slots:
    void preservesScores_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("label");
        QTest::addColumn<int>("expected");
        QTest::newRow("exact") << QStringLiteral("save") << QStringLiteral("File Save As") << 10890;
        QTest::newRow("prefix-tokens") << QStringLiteral("sav as") << QStringLiteral("File Save As") << 2020;
        QTest::newRow("typo") << QStringLiteral("find replce") << QStringLiteral("Edit Find and Replace") << 1730;
        QTest::newRow("phrase") << QStringLiteral("open recent") << QStringLiteral("File Open Recent Documents") << 11590;
        QTest::newRow("no-match") << QStringLiteral("zzzzzz") << QStringLiteral("File Save As") << 0;
        for (int length : {63, 64, 65, 66}) {
            const QString label(length, QLatin1Char('a'));
            QString query = label;
            query[32] = QLatin1Char('b');
            QTest::addRow("typo-%d", length) << query << label << (250 + 30 * length);
        }
        QString label(65, QLatin1Char('a'));
        label[30] = QLatin1Char('b');
        QTest::newRow("insert-at-inline-boundary") << QString(64, QLatin1Char('a')) << label << 2170;
    }
    void preservesScores()
    {
        QFETCH(QString, query);
        QFETCH(QString, label);
        QFETCH(int, expected);
        // An unstarted timer disables the deadline for score assertions.
        const QElapsedTimer noDeadline;
        QCOMPARE(Matching::calculateFuzzyScore(query, Matching::tokenizeText(query), label,
                                               Matching::tokenizeText(label), noDeadline), expected);
    }
    void ranksColourBeforeClojure()
    {
        const QString query = QStringLiteral("colour");
        const auto tokens = Matching::tokenizeText(query);
        const QElapsedTimer timer;
        const QString path = QStringLiteral("Visualizza » Tema di colori dell'editor » Ayu chiaro");
        const QString leaf = QStringLiteral("Clojure");
        QCOMPARE(Matching::calculateFuzzyScore(query, tokens, path, Matching::tokenizeText(path), timer), 430);
        QCOMPARE(Matching::calculateFuzzyScore(query, tokens, leaf, Matching::tokenizeText(leaf), timer, true), 380);
    }
    void averagesLeafBonus_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("label");
        QTest::addColumn<int>("bonus");
        QTest::newRow("contiguous") << QStringLiteral("save as") << QStringLiteral("Save As") << 500;
        QTest::newRow("one-edit") << QStringLiteral("colour") << QStringLiteral("Colori") << 250;
        QTest::newRow("mixed") << QStringLiteral("save colour") << QStringLiteral("Save Colori") << 375;
        QTest::newRow("two-edits") << QStringLiteral("save colour") << QStringLiteral("Save Clojure") << 300;
        QTest::newRow("three") << QStringLiteral("sav ocu pdf") << QStringLiteral("Save document PDF") << 500;
        QTest::newRow("rounded") << QStringLiteral("save colour pdf") << QStringLiteral("Save Colori PDF") << 417;
        QTest::newRow("distinct") << QStringLiteral("save save") << QStringLiteral("Save") << 0;
    }
    void averagesLeafBonus()
    {
        QFETCH(QString, query);
        QFETCH(QString, label);
        QFETCH(int, bonus);
        const auto tokens = Matching::tokenizeText(query);
        const auto words = Matching::tokenizeText(label);
        const QElapsedTimer timer;
        const int base = Matching::calculateFuzzyScore(query, tokens, label, words, timer);
        QCOMPARE(Matching::calculateFuzzyScore(query, tokens, label, words, timer, true), base + bonus);
    }
    void respectsSharedDeadline()
    {
        const QString query = QStringLiteral("save");
        const QString label = QStringLiteral("File Save As");
        const auto queryTokens = Matching::tokenizeText(query);
        const auto labelTokens = Matching::tokenizeText(label);
        const QElapsedTimer noDeadline;
        QVERIFY(Matching::calculateFuzzyScore(query, queryTokens, label, labelTokens, noDeadline) > 0);

        QElapsedTimer freshTimer;
        freshTimer.start();
        QVERIFY(Matching::calculateFuzzyScore(query, queryTokens, label, labelTokens, freshTimer) > 0);

        QElapsedTimer timer;
        timer.start();
        QTest::qWait(20);
        // Repeated comparisons must use the original deadline, not restart it.
        QCOMPARE(Matching::calculateFuzzyScore(query, queryTokens, label, labelTokens, timer), 0);
        QCOMPARE(Matching::calculateFuzzyScore(query, queryTokens, label, labelTokens, timer), 0);
    }
    void boundsImpossibleAssignment()
    {
        const QString query = QStringLiteral("orchid quartz velvet zzz zzz zzz");
        const QString label = QStringLiteral("orchid quartz velvet ").repeated(500) + QStringLiteral("zzz zzz");
        const auto queryTokens = Matching::tokenizeText(query);
        const auto labelTokens = Matching::tokenizeText(label);
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(Matching::calculateFuzzyScore(query, queryTokens, label, labelTokens, timer), 0);
        // Generous allowance for instrumented builds and loaded CI machines;
        // the unbounded Release implementation takes several seconds here.
        QVERIFY2(timer.elapsed() < 1000, "Fuzzy scoring did not yield promptly");
    }
};

QTEST_GUILESS_MAIN(AppMenuSearchTest)
#include "AppMenuSearchTest.moc"
