// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

namespace komai::media {

// Coalesces concurrent identical byte-level media fetches. The full-screen media
// overlay shows two Image elements for the same media at once (imgRest at display
// size, imgFull at native size), plus an animated image for GIFs; on cold start
// all of them request the original before the SDK store cache populates, so
// without coalescing each spawns its own multi-second download of the same bytes.
// Requests sharing a fetch key attach to the first (the "leader"); the leader
// performs the single network fetch and hands the resulting bytes to every waiter,
// each of which decodes/resizes independently for its own display size. Only
// MxcImageProvider leads, as it owns the retry backoff for these fetches.
class InflightByteFetches
{
public:
    using Waiter = std::function<void(const std::optional<QByteArray> &, const QString &)>;

    // Returns true if the caller is the leader and must perform the fetch (then
    // call finish()); returns false if an identical fetch is already in flight, in
    // which case `w` has been queued to receive that fetch's result.
    bool join(const QString &key, Waiter w)
    {
        QMutexLocker locker(&mutex_);
        auto it = entries_.find(key);
        if (it != entries_.end()) {
            it->waiters.push_back(std::move(w));
            return false;
        }
        entries_.insert(key, Entry{});
        return true;
    }

    // Queues `w` for an identical fetch already in flight. Returns false, without
    // queuing, when there is none.
    bool attach(const QString &key, Waiter w)
    {
        QMutexLocker locker(&mutex_);
        auto it = entries_.find(key);
        if (it == entries_.end())
            return false;
        it->waiters.push_back(std::move(w));
        return true;
    }

    // Called by the leader once its fetch resolves. Removes the in-flight entry and
    // returns the queued waiters so the leader can deliver the result to each.
    std::vector<Waiter> finish(const QString &key)
    {
        QMutexLocker locker(&mutex_);
        auto it = entries_.find(key);
        if (it == entries_.end())
            return {};
        auto waiters = std::move(it->waiters);
        entries_.erase(it);
        return waiters;
    }

private:
    struct Entry
    {
        std::vector<Waiter> waiters;
    };

    QMutex mutex_;
    QHash<QString, Entry> entries_;
};

inline InflightByteFetches &
inflightByteFetches()
{
    static InflightByteFetches instance;
    return instance;
}

// Identical (handle, item, fetch size, crop) fetches share one download. A 0x0
// fetch size is the full original file of the media sourceKey names (see
// MatrixBackendRuntimeService::timelineMediaDescriptor()); the key is part of
// the fetch identity, so a load after an edit never receives the old media.
inline QString
inflightFetchKey(quint64 handleId,
                 const QString &itemId,
                 int width,
                 int height,
                 bool crop,
                 const QString &sourceKey = {})
{
    return QStringLiteral("%1|%2|%3x%4|%5|%6")
      .arg(static_cast<qulonglong>(handleId))
      .arg(itemId)
      .arg(width)
      .arg(height)
      .arg(crop ? 1 : 0)
      .arg(sourceKey);
}

}
