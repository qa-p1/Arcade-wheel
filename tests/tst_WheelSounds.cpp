// Wheel's sound moments (SOUND-SPEC §4, plan Task 11), recorded through Link's ArcadeSound.
#include "core/WheelSounds.h"

#include <ArcadeSound.h>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

using namespace ArcadeLink;

namespace {
struct Record : SoundOutput {
    QStringList *clips;
    QList<double> *gains;
    Record(QStringList *c, QList<double> *g) : clips(c), gains(g) {}
    void play(const QString &clip, const QByteArray &, double gain) override
    {
        clips->append(clip);
        gains->append(gain);
    }
};
} // namespace

class TestWheelSounds : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QStringList clips;
    QList<double> gains;
    std::unique_ptr<ArcadeSound> player;
    WheelSounds sounds;

private slots:
    void init()
    {
        clips.clear();
        gains.clear();
        player = std::make_unique<ArcadeSound>(QStringLiteral("arcade.wheel"), Locations::under(dir.path()), std::make_unique<Record>(&clips, &gains),
                                               -5000, [] { return OsSoundGates{}; });
        sounds = WheelSounds{};
        sounds.setPlayer(player.get());
    }

    void flick_and_pick()
    {
        sounds.opened();
        QTest::qWait(70);
        sounds.hovered(1);
        QTest::qWait(70);
        sounds.hovered(2);
        QTest::qWait(70);
        sounds.released(WheelSounds::Release::Picked);
        QCOMPARE(clips, (QStringList{"open", "tick", "tick", "select"}));
    }

    void release_centre()
    {
        const QJsonObject app{{"type", "application"}};
        QCOMPARE(WheelSounds::releaseFor(-1, app, {}), WheelSounds::Release::Centre);
        QCOMPARE(WheelSounds::releaseFor(0, QJsonObject{{"type", "none"}}, QStringLiteral("Choose an action")), WheelSounds::Release::Centre);
        QCOMPARE(WheelSounds::releaseFor(0, QJsonObject{}, {}), WheelSounds::Release::Centre);
        QCOMPARE(WheelSounds::releaseFor(2, app, {}), WheelSounds::Release::Picked);
        sounds.opened();
        QTest::qWait(70);
        sounds.released(WheelSounds::Release::Centre);
        QCOMPARE(clips, (QStringList{"open", "close"}));
    }

    void sub_and_disabled()
    {
        QCOMPARE(WheelSounds::releaseFor(1, QJsonObject{{"type", "application"}}, QStringLiteral("Application is not installed")),
                 WheelSounds::Release::Disabled);
        sounds.deckChanged();
        QTest::qWait(70);
        sounds.released(WheelSounds::Release::Disabled);
        QCOMPARE(clips, (QStringList{"sub", "nope"}));
    }

    void leaving_every_slice_is_silent()
    {
        sounds.hovered(-1);
        QVERIFY(clips.isEmpty());
    }

    void pitched_hover_setting()
    {
        sounds.apply(QJsonObject{{"pitch", true}});
        sounds.hovered(0);
        QTest::qWait(70);
        sounds.hovered(7); // eight slices share six pitches
        QCOMPARE(clips, (QStringList{"tick-0", "tick-1"}));
    }

    void own_settings_override_the_suite()
    {
        sounds.apply(QJsonObject{{"enabled", false}});
        sounds.opened();
        QVERIFY(clips.isEmpty());
        sounds.apply(QJsonObject{{"volume", 30}});
        sounds.opened();
        QCOMPARE(clips, (QStringList{"open"}));
        QVERIFY2(qAbs(gains.first() - 0.3) < 0.05, qPrintable(QString::number(gains.first())));
    }

    void without_a_player_nothing_happens()
    {
        WheelSounds silent;
        silent.opened();
        silent.hovered(3);
        silent.released(WheelSounds::Release::Picked);
        QVERIFY(clips.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestWheelSounds)
#include "tst_WheelSounds.moc"
