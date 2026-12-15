#include "core/WheelSounds.h"

#include <ArcadeSound.h>

#include <optional>

namespace {
// Six pitches for wheel.hover (tick-0 … tick-5); decks have up to eight slices.
constexpr int kPitches = 6;

std::optional<bool> flag(const QJsonObject &o, const char *key)
{
    const auto v = o.value(QLatin1String(key));
    return v.isBool() ? std::optional<bool>(v.toBool()) : std::nullopt;
}
} // namespace

WheelSounds::Release WheelSounds::releaseFor(int index, const QJsonObject &action, const QString &unavailableReason)
{
    const QString type = action.value(QStringLiteral("type")).toString();
    if (index < 0 || action.isEmpty() || type.isEmpty() || type == QStringLiteral("none")) return Release::Centre;
    return unavailableReason.isEmpty() ? Release::Picked : Release::Disabled;
}

void WheelSounds::apply(const QJsonObject &sound)
{
    m_pitched = sound.value(QStringLiteral("pitch")).toBool(false);
    if (!m_player) return;
    const auto volume = sound.value(QStringLiteral("volume"));
    m_player->setOverride(flag(sound, "enabled"), volume.isDouble() ? std::optional<int>(qBound(0, volume.toInt(), 100)) : std::nullopt,
                          flag(sound, "frequent"));
}

void WheelSounds::opened()
{
    if (m_player) m_player->play(QStringLiteral("wheel.open"));
}

void WheelSounds::hovered(int index)
{
    if (!m_player || index < 0) return;
    if (m_pitched) m_player->playVariant(QStringLiteral("wheel.hover"), index % kPitches);
    else m_player->play(QStringLiteral("wheel.hover"));
}

void WheelSounds::released(Release how)
{
    if (!m_player) return;
    switch (how) {
    case Release::Picked: m_player->play(QStringLiteral("wheel.select")); break;
    case Release::Centre: m_player->play(QStringLiteral("wheel.cancel")); break;
    case Release::Disabled: m_player->play(QStringLiteral("wheel.disabled")); break;
    }
}

void WheelSounds::deckChanged()
{
    if (m_player) m_player->play(QStringLiteral("wheel.sub"));
}
