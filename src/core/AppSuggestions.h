#pragma once

#include "core/DiscoveredApplication.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>

// Which installed applications to suggest first when a slot is being filled: Arcade Control's
// search snapshot (how often each app is used, 0-100, Link 1.4) blended with what was picked
// in Wheel's own action picker before. Without Control or any picks every rank is 0 and the
// picker keeps its alphabetical list.
namespace AppSuggestions {

// The installed apps Control's snapshot ranks, by Wheel's app id. Matched by mergeKey
// ("app:<desktop id without .desktop>" on Linux, "app:<bundle id>" on macOS), else by title.
QHash<QString, int> controlScores(const QByteArray &snapshot, const QVector<DiscoveredApplication> &apps);

// The picker's own frecency: {id: {count, last}} (last in ms since the epoch).
// Each pick counts 1, halved every 14 days; mapped to 0-100 against the best app.
QHash<QString, int> pickerScores(const QJsonObject &picks, qint64 nowMs);
QJsonObject notePick(QJsonObject picks, const QString &id, qint64 nowMs);

// 60 % Control, 40 % the picker; an app known to one source only keeps that score.
QHash<QString, int> blend(const QHash<QString, int> &control, const QHash<QString, int> &picker);

// The picker's ranks for apps not in `exclude` (the deck's apps), capped to the top `limit`.
QHash<QString, int> top(const QHash<QString, int> &ranks, const QStringList &exclude, int limit);

} // namespace AppSuggestions
