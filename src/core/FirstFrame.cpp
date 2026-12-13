#include "core/FirstFrame.h"

#include <QJsonValue>
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>

void FirstFrameStats::record(qint64 ms)
{
    // A show that took a minute was not one the user waited for (the machine slept, a debugger).
    if (ms < 0 || ms > MaxSampleMs) return;
    if (m_recent.size() == Window) m_recent.removeFirst();
    m_recent.append(ms);
}

QJsonObject FirstFrameStats::toJson() const
{
    if (m_recent.isEmpty()) {
        return {{QStringLiteral("last"), QJsonValue::Null}, {QStringLiteral("p95"), QJsonValue::Null}, {QStringLiteral("samples"), 0}};
    }
    QList<qint64> sorted = m_recent;
    std::sort(sorted.begin(), sorted.end());
    const qsizetype rank = std::max<qsizetype>(1, (sorted.size() * 95 + 99) / 100);
    return {{QStringLiteral("last"), m_recent.last()}, {QStringLiteral("p95"), sorted.at(rank - 1)}, {QStringLiteral("samples"), samples()}};
}

namespace {
QMutex &lock()
{
    static QMutex mutex;
    return mutex;
}
FirstFrameStats &stats()
{
    static FirstFrameStats shared;
    return shared;
}
} // namespace

void FirstFrame::record(qint64 ms)
{
    QMutexLocker guard(&lock());
    stats().record(ms);
}

QJsonObject FirstFrame::json()
{
    QMutexLocker guard(&lock());
    return stats().toJson();
}
