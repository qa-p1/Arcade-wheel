#include "core/AppSuggestions.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace AppSuggestions {

namespace {
constexpr double HalfLifeMs = 14.0 * 24 * 60 * 60 * 1000;
constexpr int MaxPicks = 200;

// "kde4/org.kde.foo.desktop" -> "kde4-org.kde.foo" (the desktop-entry id form).
QString desktopKey(const QString &id)
{
    QString key = id;
    if (key.endsWith(QLatin1String(".desktop"))) key.chop(8);
    key.replace(QLatin1Char('/'), QLatin1Char('-'));
    return key;
}

double decayed(const QJsonObject &entry, qint64 nowMs)
{
    const double count = entry.value(QStringLiteral("count")).toDouble();
    const double age = std::max<double>(0, static_cast<double>(nowMs) - entry.value(QStringLiteral("last")).toDouble());
    return count > 0 ? count * std::pow(0.5, age / HalfLifeMs) : 0;
}
} // namespace

QHash<QString, int> controlScores(const QByteArray &snapshot, const QVector<DiscoveredApplication> &apps)
{
    QHash<QString, int> scores;
    const QJsonObject root = QJsonDocument::fromJson(snapshot).object();
    if (root.value(QStringLiteral("schema")).toInt() != 1) return scores;
    QHash<QString, QString> byKey, byTitle;
    for (const auto &app : apps) {
        byKey.insert(desktopKey(app.id), app.id);
        const int slash = app.id.lastIndexOf(QLatin1Char('/'));
        if (slash >= 0) byKey.insert(desktopKey(app.id.mid(slash + 1)), app.id);
        byTitle.insert(app.name.toCaseFolded(), app.id);
    }
    for (const QJsonValue &value : root.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("kind")).toString() != QLatin1String("app")) continue;
        const int score = std::clamp(item.value(QStringLiteral("score")).toInt(), 0, 100);
        if (score <= 0) continue;
        QString id;
        const QString merge = item.value(QStringLiteral("mergeKey")).toString();
        if (merge.startsWith(QLatin1String("app:"))) id = byKey.value(desktopKey(merge.mid(4)));
        if (id.isEmpty()) id = byTitle.value(item.value(QStringLiteral("title")).toString().toCaseFolded());
        if (!id.isEmpty()) scores[id] = std::max(scores.value(id), score);
    }
    return scores;
}

QHash<QString, int> pickerScores(const QJsonObject &picks, qint64 nowMs)
{
    QHash<QString, double> raw;
    double best = 0;
    for (auto it = picks.begin(); it != picks.end(); ++it) {
        const double value = decayed(it.value().toObject(), nowMs);
        if (value <= 0) continue;
        raw.insert(it.key(), value);
        best = std::max(best, value);
    }
    QHash<QString, int> scores;
    for (auto it = raw.cbegin(); it != raw.cend(); ++it) {
        const int score = static_cast<int>(std::lround(it.value() / best * 100.0));
        if (score > 0) scores.insert(it.key(), score);
    }
    return scores;
}

QJsonObject notePick(QJsonObject picks, const QString &id, qint64 nowMs)
{
    if (id.isEmpty()) return picks;
    const double count = decayed(picks.value(id).toObject(), nowMs) + 1.0;
    picks.insert(id, QJsonObject{{QStringLiteral("count"), count}, {QStringLiteral("last"), static_cast<double>(nowMs)}});
    while (picks.size() > MaxPicks) {
        QString weakest;
        double low = 0;
        for (auto it = picks.begin(); it != picks.end(); ++it) {
            const double value = decayed(it.value().toObject(), nowMs);
            if (weakest.isEmpty() || value < low) {
                weakest = it.key();
                low = value;
            }
        }
        picks.remove(weakest);
    }
    return picks;
}

QHash<QString, int> blend(const QHash<QString, int> &control, const QHash<QString, int> &picker)
{
    QHash<QString, int> ranks;
    QSet<QString> ids;
    for (auto it = control.cbegin(); it != control.cend(); ++it) ids.insert(it.key());
    for (auto it = picker.cbegin(); it != picker.cend(); ++it) ids.insert(it.key());
    for (const QString &id : ids) {
        const bool c = control.contains(id), p = picker.contains(id);
        const int rank = c && p ? static_cast<int>(std::lround(control.value(id) * 0.6 + picker.value(id) * 0.4))
                                : (c ? control.value(id) : picker.value(id));
        if (rank > 0) ranks.insert(id, rank);
    }
    return ranks;
}

QHash<QString, int> top(const QHash<QString, int> &ranks, const QStringList &exclude, int limit)
{
    QList<QPair<QString, int>> list;
    for (auto it = ranks.cbegin(); it != ranks.cend(); ++it)
        if (!exclude.contains(it.key())) list.append({it.key(), it.value()});
    std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    QHash<QString, int> result;
    for (int i = 0; i < list.size() && i < limit; ++i) result.insert(list.at(i).first, list.at(i).second);
    return result;
}

} // namespace AppSuggestions
