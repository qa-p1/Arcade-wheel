#pragma once

#include <QJsonObject>
#include <QList>

// PERF-3 (Link 1.4): how long the wheel takes from opening (after the hold delay) to its first painted frame.
// The last 20 shows; `toJson()` gives `{last, p95, samples}` with a nearest-rank p95, null before the first show.
// Recorded on the GUI thread and read by Link's status on its I/O thread, so the global copy is locked.
class FirstFrameStats {
public:
    static constexpr int Window = 20;
    static constexpr qint64 MaxSampleMs = 60000;

    void record(qint64 ms);
    QJsonObject toJson() const;
    int samples() const { return static_cast<int>(m_recent.size()); }

private:
    QList<qint64> m_recent;
};

namespace FirstFrame {
void record(qint64 ms);
QJsonObject json();
} // namespace FirstFrame
