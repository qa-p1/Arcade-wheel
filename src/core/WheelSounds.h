#pragma once
// Wheel's sounds (Arcade Link SPEC §8.8): which moment plays which event.
// The controller reports moments; this decides the event and plays it
// through Link's ArcadeSound, which applies every rule (off, volume, the OS
// sound settings, start quiet, bursts).

#include <QJsonObject>
#include <QString>

namespace ArcadeLink {
class ArcadeSound;
}

class WheelSounds {
public:
    enum class Release { Picked,
                         Centre,
                         Disabled };

    // How a release ends: nothing under the pointer (or an empty slice) is the centre,
    // a slice that can't run now is disabled.
    static Release releaseFor(int index, const QJsonObject &action, const QString &unavailableReason);

    // nullptr is silent.
    void setPlayer(ArcadeLink::ArcadeSound *player) { m_player = player; }
    ArcadeLink::ArcadeSound *player() const { return m_player; }
    // The config's "sound" section: enabled, volume and frequent follow all Arcade apps
    // until set; pitch gives each slice its own tick.
    void apply(const QJsonObject &sound);

    void opened();
    void hovered(int index);
    void released(Release how);
    void deckChanged();

private:
    ArcadeLink::ArcadeSound *m_player = nullptr;
    bool m_pitched = false;
};
