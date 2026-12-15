#include "core/AppSuggestions.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QtTest>

class AppSuggestionsTest : public QObject {
    Q_OBJECT

    static QByteArray snapshot(const QJsonArray &items, int schema = 1)
    {
        return QJsonDocument(QJsonObject{{"schema", schema}, {"app", "arcade.control"}, {"items", items}}).toJson();
    }
    static QJsonObject item(const QString &mergeKey, const QString &title, int score, const QString &kind = "app")
    {
        return {{"kind", kind}, {"mergeKey", mergeKey}, {"title", title}, {"score", score}};
    }

private slots:
    void controlMatchesDesktopIdsBundleIdsAndTitles()
    {
        const QVector<DiscoveredApplication> apps{
            {"org.mozilla.firefox.desktop", "Firefox", {}, {}},
            {"kde4/org.kde.kate.desktop", "Kate", {}, {}},
            {"com.apple.Safari", "Safari", {}, {}},
            {"win-startmenu:C:/ProgramData/Microsoft/Windows/Start Menu/Programs/Notepad++.lnk", "Notepad++", {}, {}},
            {"org.gnome.Unused.desktop", "Unused", {}, {}}};
        const auto scores = AppSuggestions::controlScores(snapshot({item("app:org.mozilla.firefox", "Firefox", 100),
                                                                    item("app:org.kde.kate", "Kate", 40),
                                                                    item("app:com.apple.Safari", "Safari", 70),
                                                                    item("app:winget:Notepad++.Notepad++", "notepad++", 55),
                                                                    item("app:org.gnome.Unused", "Unused", 0),
                                                                    item("app:not.installed", "Missing", 90),
                                                                    item("tool:x", "Firefox", 99, "tool")}),
                                                          apps);
        QCOMPARE(scores.value("org.mozilla.firefox.desktop"), 100);
        QCOMPARE(scores.value("kde4/org.kde.kate.desktop"), 40);
        QCOMPARE(scores.value("com.apple.Safari"), 70);
        QCOMPARE(scores.value("win-startmenu:C:/ProgramData/Microsoft/Windows/Start Menu/Programs/Notepad++.lnk"), 55);
        QVERIFY(!scores.contains("org.gnome.Unused.desktop"));
        QCOMPARE(scores.size(), 4);
    }

    void aMissingOrUnknownSnapshotSuggestsNothing()
    {
        const QVector<DiscoveredApplication> apps{{"a.desktop", "A", {}, {}}};
        QVERIFY(AppSuggestions::controlScores({}, apps).isEmpty());
        QVERIFY(AppSuggestions::controlScores("not json", apps).isEmpty());
        QVERIFY(AppSuggestions::controlScores(snapshot({item("app:a", "A", 50)}, 2), apps).isEmpty());
    }

    void picksDecayAndRankAgainstTheBest()
    {
        const qint64 day = 24LL * 60 * 60 * 1000, now = 100 * day;
        QJsonObject picks;
        picks = AppSuggestions::notePick(picks, "a", now - 14 * day);
        picks = AppSuggestions::notePick(picks, "a", now - 14 * day);
        picks = AppSuggestions::notePick(picks, "b", now);
        const auto scores = AppSuggestions::pickerScores(picks, now);
        // a: two picks two weeks ago = 1.0 now; b: one pick today = 1.0.
        QCOMPARE(scores.value("a"), 100);
        QCOMPARE(scores.value("b"), 100);
        picks = AppSuggestions::notePick(picks, "b", now);
        const auto later = AppSuggestions::pickerScores(picks, now);
        QCOMPARE(later.value("b"), 100);
        QCOMPARE(later.value("a"), 50);
        QVERIFY(AppSuggestions::pickerScores({}, now).isEmpty());
    }

    void picksStayBounded()
    {
        QJsonObject picks;
        for (int i = 0; i < 250; ++i) picks = AppSuggestions::notePick(picks, QString::number(i), i * 1000);
        QCOMPARE(picks.size(), 200);
        QVERIFY(picks.contains("249"));
        QVERIFY(!picks.contains("0"));
    }

    void blendAndTopLeaveOutTheDeck()
    {
        const auto ranks = AppSuggestions::blend({{"a", 100}, {"b", 50}}, {{"b", 100}, {"c", 30}});
        QCOMPARE(ranks.value("a"), 100);
        QCOMPARE(ranks.value("b"), 70);
        QCOMPARE(ranks.value("c"), 30);
        const auto top = AppSuggestions::top(ranks, {"a"}, 1);
        QCOMPARE(top.size(), 1);
        QCOMPARE(top.value("b"), 70);
    }
};

QTEST_GUILESS_MAIN(AppSuggestionsTest)
#include "tst_AppSuggestions.moc"
