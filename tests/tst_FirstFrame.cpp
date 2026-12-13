#include "core/FirstFrame.h"

#include <QJsonValue>
#include <QTest>

class FirstFrameTest : public QObject {
    Q_OBJECT
private slots:
    void emptyIsNull()
    {
        const auto json = FirstFrameStats().toJson();
        QVERIFY(json.value("last").isNull());
        QVERIFY(json.value("p95").isNull());
        QCOMPARE(json.value("samples").toInt(), 0);
    }

    void p95IsNearestRankOverTheLastTwenty()
    {
        FirstFrameStats stats;
        stats.record(900); // a cold start, pushed out by 20 warm shows
        for (int ms = 1; ms <= 20; ++ms) stats.record(ms * 10);
        const auto json = stats.toJson();
        QCOMPARE(json.value("samples").toInt(), 20);
        QCOMPARE(json.value("last").toInteger(), 200);
        // ceil(0.95 * 20) = 19th smallest.
        QCOMPARE(json.value("p95").toInteger(), 190);
    }

    void aMinuteIsNotASample()
    {
        FirstFrameStats stats;
        stats.record(FirstFrameStats::MaxSampleMs + 1);
        stats.record(-1);
        QCOMPARE(stats.samples(), 0);
        stats.record(42);
        QCOMPARE(stats.toJson().value("p95").toInteger(), 42);
    }
};

QTEST_GUILESS_MAIN(FirstFrameTest)
#include "tst_FirstFrame.moc"
