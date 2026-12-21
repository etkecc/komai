// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAudioOutput>
#include <QMediaPlayer>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVideoSink>

#include <optional>

#include "matrix/backend/MatrixBackendRuntimeService.h"

// Media player for timeline media: streams through the local media proxy where possible, and
// otherwise downloads the file into the media cache and plays it from there.
class MxcMediaProxy : public QMediaPlayer
{
    Q_OBJECT
    QML_NAMED_ELEMENT(MxcMedia)

    Q_PROPERTY(QObject *roomm READ room WRITE setRoom NOTIFY roomChanged REQUIRED)
    Q_PROPERTY(QString eventId READ eventId WRITE setEventId NOTIFY eventIdChanged)
    // The row's mediaSourceKey: names the exact media to play, which an edit can
    // replace under the same event id. Empty (media overlay): the event's media
    // at load time. A change unloads the player; QML decides whether to load
    // again (sourceReplaced()).
    Q_PROPERTY(QString sourceKey READ sourceKey WRITE setSourceKey NOTIFY sourceKeyChanged)
    Q_PROPERTY(
      QString mimeTypeHint READ mimeTypeHint WRITE setMimeTypeHint NOTIFY mimeTypeHintChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
    Q_PROPERTY(bool encrypted READ isEncrypted NOTIFY encryptedChanged)
    Q_PROPERTY(bool recoveringFromStreamingFallback READ recoveringFromStreamingFallback NOTIFY
                 recoveringFromStreamingFallbackChanged)
    // True while a load/download is in flight but playback hasn't started yet,
    // so the UI can show a spinner instead of a dead-looking play button.
    Q_PROPERTY(bool buffering READ buffering NOTIFY bufferingChanged)
    // Fraction (0..1) of the full-file download completed, or -1 while no
    // download with a known total is running — so the UI can show a real
    // percentage instead of an indeterminate spinner during download-then-play.
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY downloadProgressChanged)
    Q_PROPERTY(int orientation READ orientation NOTIFY orientationChanged)
    Q_PROPERTY(float volume READ volume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY mutedChanged)
    // When true, audio output is never created — suitable for muted GIF-like video playback.
    Q_PROPERTY(bool skipAudioOutput READ skipAudioOutput WRITE setSkipAudioOutput NOTIFY
                 skipAudioOutputChanged)

public:
    MxcMediaProxy(QObject *parent = nullptr);
    ~MxcMediaProxy()
    {
        killPlayback();
        this->setSourceDevice(nullptr);
    }

    // Immediately silence and stop playback — no lingering audio.
    Q_INVOKABLE void killPlayback()
    {
        const bool wasLoaded = loaded();
        pausedAudioOutputReleaseTimer_.stop();
        streamingWatchdog_.stop();
        stopDownloadProgressPolling();
        ++loadGeneration_;
        // Disarm the streaming fallback first: stopping or clearing the source
        // can synchronously report NoMedia, which would otherwise look like a
        // failed stream and start a full download.
        streaming_                   = false;
        streamingFallbackAttempted_  = false;
        streamingLoadStarted_        = false;
        resumePositionAfterFallback_ = -1;
        if (auto output = audioOutput())
            output->setMuted(true);
        stop();
        releaseAudioOutput();
        setSource(QUrl());
        releaseProxyUrl();
        setRecoveringFromStreamingFallback(false);
        setBuffering(false);
        // A stopped stream no longer counts as loaded (a cache file still does).
        if (loaded() != wasLoaded)
            emit loadedChanged();
    }

    bool loaded() const { return !localFile_.isEmpty() || streaming_; }
    bool buffering() const { return buffering_; }
    double downloadProgress() const { return downloadProgress_; }
    bool isEncrypted() const { return encrypted_; }
    bool recoveringFromStreamingFallback() const { return recoveringFromStreamingFallback_; }
    QString eventId() const { return eventId_; }
    QString sourceKey() const { return sourceKey_; }
    void setSourceKey(QString sourceKey);
    QString mimeTypeHint() const { return mimeTypeHint_; }
    QObject *room() const { return room_; }
    void setEventId(QString newEventId);
    void setMimeTypeHint(QString mimeTypeHint)
    {
        if (mimeTypeHint_ == mimeTypeHint)
            return;

        mimeTypeHint_ = std::move(mimeTypeHint);
        emit mimeTypeHintChanged();
    }
    void setRoom(QObject *room)
    {
        room_ = room;
        emit roomChanged();
    }
    int orientation() const;

    float volume() const { return volume_; }
    bool muted() const { return muted_; }
    void setVolume(float val)
    {
        volume_ = val;
        if (auto output = audioOutput()) {
            output->setVolume(QAudio::convertVolume(
              val, QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale));
        }
        emit volumeChanged();
    }
    void setMuted(bool val)
    {
        muted_ = val;
        if (auto output = audioOutput()) {
            output->setMuted(val);
        }
        emit mutedChanged();
    }

    bool skipAudioOutput() const { return skipAudioOutput_; }
    void setSkipAudioOutput(bool val)
    {
        if (skipAudioOutput_ == val)
            return;
        skipAudioOutput_ = val;
        emit skipAudioOutputChanged();
    }

signals:
    void roomChanged();
    void eventIdChanged();
    void sourceKeyChanged();
    // sourceKey replaced a previous one and the player dropped that media.
    void sourceReplaced();
    void mimeTypeHintChanged();
    void loadedChanged();
    void newBuffer(QUrl, QIODevice *buf);

    void orientationChanged();
    void encryptedChanged();
    void recoveringFromStreamingFallbackChanged();
    void bufferingChanged();
    void downloadProgressChanged();

    void volumeChanged();
    void mutedChanged();
    void skipAudioOutputChanged();

public slots:
    void startDownload(bool onlyCached = false);
    void ensureAudioReady();

private:
    void createAudioOutputIfNeeded();
    void releaseAudioOutput();
    // Tell the media proxy we are done with the URL we streamed from, so it can
    // drop that stream's download buffer.
    void releaseProxyUrl();
    // Play a fully downloaded file from the media cache. FFmpeg reads it from
    // disk, so the file is not held in memory.
    void playLocalFile(const QString &path);
    // Loads the media descriptor names: cache file, stream, or full download.
    void loadMedia(const komai::MatrixBackendRuntimeService::TimelineMediaDescriptor &descriptor,
                   bool onlyCached);
    // Stops and forgets the current media (another event or source now).
    void unloadMedia();
    // Abandon a failed proxy stream and play from a full local download instead.
    // Returns true if a fallback download was started; false if there was nothing
    // to fall back to (not streaming, or already attempted).
    bool fallBackToFullDownload();
    void setRecoveringFromStreamingFallback(bool recovering)
    {
        if (recoveringFromStreamingFallback_ == recovering)
            return;
        recoveringFromStreamingFallback_ = recovering;
        emit recoveringFromStreamingFallbackChanged();
    }
    void setBuffering(bool buffering)
    {
        if (buffering_ == buffering)
            return;
        buffering_ = buffering;
        emit bufferingChanged();
    }
    void setDownloadProgress(double progress)
    {
        if (downloadProgress_ == progress)
            return;
        downloadProgress_ = progress;
        emit downloadProgressChanged();
    }
    void stopDownloadProgressPolling()
    {
        downloadProgressPollTimer_.stop();
        setDownloadProgress(-1);
    }

    QObject *room_ = nullptr;
    QString eventId_;
    QString sourceKey_;
    // The media the current load plays: the full-download fallback after a
    // failed stream fetches this same media.
    std::optional<komai::MatrixBackendRuntimeService::TimelineMediaDescriptor> loadDescriptor_;
    QString mimeTypeHint_;
    // Media cache file we play from, once downloaded. Kept after killPlayback()
    // so the item still counts as loaded.
    QString localFile_;
    // Bumped by every startDownload() and killPlayback(), so completions of an
    // earlier load (download finished, cache hit queued) can tell they are stale.
    quint64 loadGeneration_ = 0;
    QString proxyUrl_;
    uint64_t proxyHandleId_               = 0;
    float volume_                         = 1.f;
    bool muted_                           = false;
    bool skipAudioOutput_                 = false;
    bool encrypted_                       = false;
    bool streaming_                       = false;
    bool streamingFallbackAttempted_      = false;
    bool streamingLoadStarted_            = false;
    bool recoveringFromStreamingFallback_ = false;
    bool buffering_                       = false;
    double downloadProgress_              = -1;
    // Playback position to restore once the full-download fallback loads, or
    // -1 when the stream failed before or without active playback.
    qint64 resumePositionAfterFallback_ = -1;
    QTimer pausedAudioOutputReleaseTimer_{this};
    // Polls the Rust download-progress registry while the full-file download
    // thread is running; feeds the downloadProgress property.
    QTimer downloadProgressPollTimer_{this};
    // Fires if a proxy stream never reaches PlayingState in time — the signal
    // that this media can't be streamed forward (e.g. moov-at-end MP4, which
    // FFmpeg loads but silently fails to decode). Triggers the download fallback.
    QTimer streamingWatchdog_{this};
};
