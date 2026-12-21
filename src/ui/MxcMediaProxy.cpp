// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MxcMediaProxy.h"

#include <QDir>
#include <QFileInfo>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QPointer>
#include <QSaveFile>
#include <QUrl>

#include <algorithm>
#include <thread>

#include "chat/ChatPage.h"
#include "logging/Logging.h"
#include "matrix/backend/MatrixBackendRuntimeService.h"
#include "profile/Paths.h"
#include "settings/ui/facade/UserSettingsPage.h"
#include "timeline/RoomlistModel.h"
#include "timeline/TimelineViewManager.h"
#include "ui/MainWindow.h"
#include "utils/MimeTypes.h"

namespace {
uint64_t
currentMatrixRuntimeHandleId()
{
    auto *mainWindow = MainWindow::instance();
    return mainWindow ? mainWindow->matrixBackendHandleId() : 0;
}
}

MxcMediaProxy::MxcMediaProxy(QObject *parent)
  : QMediaPlayer(parent)
{
    pausedAudioOutputReleaseTimer_.setSingleShot(true);
    pausedAudioOutputReleaseTimer_.setInterval(1500);

    // If a proxy stream hasn't started playing within this window, treat it as
    // un-streamable (e.g. moov-at-end MP4, which FFmpeg loads but can't decode
    // forward) and fall back to a full download. Content that can stream —
    // audio, faststart/fragmented video — reaches PlayingState within a second
    // or two, so it is never aborted.
    streamingWatchdog_.setSingleShot(true);
    streamingWatchdog_.setInterval(8000);
    connect(&streamingWatchdog_, &QTimer::timeout, this, [this] {
        if (!streaming_ || streamingFallbackAttempted_)
            return;
        if (playbackState() == QMediaPlayer::PlayingState)
            return;
        komai::logging::ui()->info(
          "Streaming watchdog fired after {}ms without playback; falling back to full download",
          streamingWatchdog_.interval());
        fallBackToFullDownload();
    });

    connect(this,
            &QMediaPlayer::errorOccurred,
            this,
            [this](QMediaPlayer::Error error, QString errorString) {
                komai::logging::ui()->warn("Media player error {} and errorStr {}",
                                           static_cast<int>(error),
                                           errorString.toStdString());

                // When streaming via the proxy fails (e.g. upstream doesn't support Range,
                // proxy returns 416, QMediaPlayer/FFmpeg can't recover), fall back to
                // downloading the full file and playing it from the media cache. If there's
                // no fallback left, the error is terminal — stop the buffering spinner.
                if (!fallBackToFullDownload()) {
                    setBuffering(false);
                    // A cache file that fails to open (e.g. purged meanwhile) must not
                    // count as loaded, so the next attempt downloads it again.
                    if (!localFile_.isEmpty()) {
                        localFile_.clear();
                        emit loadedChanged();
                    }
                }
            });
    connect(
      this, &MxcMediaProxy::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
          komai::logging::ui()->info("Media player status {} and error {}",
                                     static_cast<int>(status),
                                     static_cast<int>(this->error()));

          // The FFmpeg backend does not reliably emit errorOccurred when a streamed
          // source fails to open — it can silently transition LoadingMedia ->
          // NoMedia/InvalidMedia with error() still NoError. Treat that as a
          // streaming failure too so the full-download fallback still kicks in;
          // otherwise the video stays stuck on its thumbnail forever.
          if (status == QMediaPlayer::LoadingMedia) {
              if (streaming_)
                  streamingLoadStarted_ = true;
          } else if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) {
              // The stream opened successfully; a later NoMedia (end/stop/loop)
              // is not a load failure and must not trigger the download fallback.
              streamingLoadStarted_ = false;
              // A stream that failed mid-playback continues from the same spot
              // in the fallback download instead of silently stopping.
              if (!streaming_ && resumePositionAfterFallback_ >= 0) {
                  const auto resumePosition    = resumePositionAfterFallback_;
                  resumePositionAfterFallback_ = -1;
                  komai::logging::ui()->info("Resuming playback at {}ms after streaming fallback",
                                             resumePosition);
                  setPosition(resumePosition);
                  play();
              }
          } else if (streamingLoadStarted_ &&
                     (status == QMediaPlayer::NoMedia || status == QMediaPlayer::InvalidMedia)) {
              if (!fallBackToFullDownload())
                  setBuffering(false);
          }
      });
    connect(
      this, &MxcMediaProxy::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState status) {
          if (status == QMediaPlayer::PlayingState) {
              // Frames are flowing now — the load is done, drop the spinner.
              // Streaming succeeded, so the un-streamable watchdog can stand down.
              streamingWatchdog_.stop();
              setBuffering(false);
              pausedAudioOutputReleaseTimer_.stop();
              if (!skipAudioOutput_)
                  createAudioOutputIfNeeded();
          } else if (status == QMediaPlayer::PausedState) {
              pausedAudioOutputReleaseTimer_.start();
          } else {
              pausedAudioOutputReleaseTimer_.stop();
              releaseAudioOutput();
          }
      });
    connect(&pausedAudioOutputReleaseTimer_, &QTimer::timeout, this, [this] {
        if (playbackState() != QMediaPlayer::PausedState)
            return;

        komai::logging::ui()->info("Releasing paused audio output after idle timeout");
        releaseAudioOutput();
    });
    connect(this, &MxcMediaProxy::metaDataChanged, [this]() { emit orientationChanged(); });

    // While the full-file download thread is running, poll the backend's
    // progress registry and feed the downloadProgress property.  Progress
    // stays -1 (indeterminate) until the download learns a total.
    downloadProgressPollTimer_.setInterval(150);
    connect(&downloadProgressPollTimer_, &QTimer::timeout, this, [this] {
        const auto handleId = currentMatrixRuntimeHandleId();
        if (handleId == 0 || eventId_.isEmpty())
            return;
        const auto [received, total] =
          komai::MatrixBackendRuntimeService::activeTimelineMediaDownloadProgress(handleId,
                                                                                  eventId_);
        if (total > 0)
            setDownloadProgress(std::min(static_cast<double>(received) / total, 1.0));
    });

    connect(ChatPage::instance()->timelineManager()->rooms(),
            &RoomlistModel::currentRoomIdChanged,
            this,
            &MxcMediaProxy::pause);
}

void
MxcMediaProxy::setSourceKey(QString sourceKey)
{
    if (sourceKey_ == sourceKey)
        return;

    const bool hadSource = !sourceKey_.isEmpty();
    sourceKey_           = std::move(sourceKey);
    // The row now shows other media (an edit).
    if (hadSource)
        unloadMedia();
    emit sourceKeyChanged();
    if (hadSource)
        emit sourceReplaced();
}

void
MxcMediaProxy::setEventId(QString newEventId)
{
    if (eventId_ == newEventId)
        return;

    eventId_ = std::move(newEventId);
    unloadMedia();
    emit eventIdChanged();
}

void
MxcMediaProxy::unloadMedia()
{
    // Also before the media finished loading: a pending download's completion
    // and the streaming fallback state belong to the old media.
    killPlayback();
    loadDescriptor_.reset();
    if (!localFile_.isEmpty()) {
        localFile_.clear();
        emit loadedChanged();
    }
}

bool
MxcMediaProxy::fallBackToFullDownload()
{
    // No-op unless we were actively streaming and haven't already fallen back —
    // this is safe to call from both errorOccurred and mediaStatusChanged.
    if (!streaming_ || streamingFallbackAttempted_)
        return false;

    komai::logging::ui()->info("Streaming failed, falling back to full download");
    streamingWatchdog_.stop();
    streamingFallbackAttempted_ = true;
    streaming_                  = false;
    // Not loaded again until the download plays: a click on an inline player
    // must load the media, not play an empty source.
    emit loadedChanged();
    streamingLoadStarted_        = false;
    resumePositionAfterFallback_ = playbackState() == QMediaPlayer::PlayingState ? position() : -1;
    setRecoveringFromStreamingFallback(true);
    stop();
    setSource(QUrl());
    releaseProxyUrl();
    // The same media the stream played, whatever the row shows by now. Keeps
    // buffering active through the download.
    if (loadDescriptor_)
        loadMedia(*loadDescriptor_, false);
    return true;
}

int
MxcMediaProxy::orientation() const
{
    // komai::logging::ui()->debug("metadata: {}",
    // availableMetaData().join(QStringLiteral(",")).toStdString());
    return metaData().value(QMediaMetaData::Orientation).toInt();
}

void
MxcMediaProxy::createAudioOutputIfNeeded()
{
    // We only set the output when playback is needed because otherwise the audio device lookup
    // takes about 500ms, which causes a lot of stutter.
    if (audioOutput())
        return;

    komai::logging::ui()->info("Set audio output");
    auto newOut = new QAudioOutput(this);
    newOut->setMuted(muted_);
    newOut->setVolume(
      QAudio::convertVolume(volume_, QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale));
    setAudioOutput(newOut);
}

void
MxcMediaProxy::releaseAudioOutput()
{
    auto *output = audioOutput();
    if (!output)
        return;

    output->setMuted(true);
    setAudioOutput(nullptr);
    output->deleteLater();
}

void
MxcMediaProxy::releaseProxyUrl()
{
    if (proxyUrl_.isEmpty())
        return;

    komai::MatrixBackendRuntimeService::unregisterTimelineMediaProxyUrl(proxyHandleId_, proxyUrl_);
    proxyUrl_.clear();
    proxyHandleId_ = 0;
}

void
MxcMediaProxy::playLocalFile(const QString &path)
{
    komai::logging::ui()->info("Playing media for event '{}' from the local disk cache",
                               eventId_.toStdString());
    setRecoveringFromStreamingFallback(false);
    localFile_ = path;
    setSource(QUrl::fromLocalFile(path));
    emit loadedChanged();
}

void
MxcMediaProxy::startDownload(bool onlyCached)
{
    if (eventId_.isEmpty())
        return;

    const auto handleId   = currentMatrixRuntimeHandleId();
    const auto descriptor = handleId == 0
                              ? std::nullopt
                              : komai::MatrixBackendRuntimeService::timelineMediaDescriptor(
                                  handleId, eventId_, sourceKey_);
    if (!descriptor) {
        ++loadGeneration_;
        komai::logging::net()->warn(
          "No timeline media for event '{}' (runtime handle {})", eventId_.toStdString(), handleId);
        setBuffering(false);
        return;
    }
    // Every step of this load (cache file, stream, download fallback) uses
    // this one descriptor.
    loadDescriptor_ = *descriptor;
    loadMedia(*descriptor, onlyCached);
}

void
MxcMediaProxy::loadMedia(
  const komai::MatrixBackendRuntimeService::TimelineMediaDescriptor &descriptor,
  bool onlyCached)
{
    const auto generation = ++loadGeneration_;
    const auto handleId   = currentMatrixRuntimeHandleId();
    const auto cacheFile  = app_paths::cache::timelineMediaFile(UserSettings::instance()->profile(),
                                                               descriptor.sourceKey);
    if (handleId == 0 || cacheFile.isEmpty()) {
        komai::logging::net()->warn("Cannot load timeline media for event '{}'",
                                    eventId_.toStdString());
        setRecoveringFromStreamingFallback(false);
        setBuffering(false);
        return;
    }
    const bool isEnc = descriptor.encrypted;
    if (isEnc != encrypted_) {
        encrypted_ = isEnc;
        emit encryptedChanged();
    }

    const QFileInfo filename(cacheFile);
    QDir().mkpath(filename.path());

    if (filename.isReadable()) {
        QTimer::singleShot(0, this, [this, generation, path = filename.filePath()] {
            if (loadGeneration_ == generation)
                playLocalFile(path);
        });
        return;
    }

    if (onlyCached)
        return;

    // Try streaming via the local media proxy (unencrypted media only).
    // Skip if this is a fallback retry after a streaming failure.
    if (!isEnc && !streamingFallbackAttempted_) {
        // The extension only hints the stream's format to FFmpeg.
        const auto mimeType = mimeTypeHint_.trimmed();
        auto proxyUrl       = komai::MatrixBackendRuntimeService::registerTimelineMediaProxyUrl(
          handleId,
          eventId_,
          descriptor.sourceKey,
          mimeType.isEmpty() ? QString{} : komai::mime_types::preferredSuffix(mimeType));
        if (proxyUrl) {
            komai::logging::ui()->info("Streaming media via proxy for event '{}'",
                                       eventId_.toStdString());
            releaseProxyUrl();
            proxyUrl_      = *proxyUrl;
            proxyHandleId_ = handleId;
            setBuffering(true);
            streaming_ = true;
            setSource(QUrl(*proxyUrl));
            // Arm the watchdog: if playback doesn't start in time, fall back.
            streamingWatchdog_.start();
            emit loadedChanged();
            return;
        }
    }
    // Fetching the full file over the network takes a moment; show a spinner
    // (or, once the download reports a total, a real percentage) until
    // playback actually starts.
    setBuffering(true);
    setDownloadProgress(-1);
    downloadProgressPollTimer_.start();
    QPointer<MxcMediaProxy> self = this;
    std::thread([filename,
                 eventId   = eventId_,
                 sourceKey = descriptor.sourceKey,
                 self,
                 generation,
                 handleId]() mutable {
        const auto context = komai::matrix_backend::blockingCallContext();
        QString error;
        auto bytes =
          komai::MatrixBackendRuntimeService::fetchActiveRoomTimelineMediaContentWithProgress(
            context, handleId, eventId, sourceKey, &error);

        QTimer::singleShot(
          0,
          ChatPage::instance(),
          [filename,
           eventId,
           self,
           generation,
           bytes = std::move(bytes),
           error = std::move(error)]() mutable {
              // The player may have been stopped or moved on to another item
              // meanwhile. The file is still worth caching then.
              const bool current = self && self->loadGeneration_ == generation;
              if (current)
                  self->stopDownloadProgressPolling();
              if (!bytes || bytes->isEmpty()) {
                  if (current) {
                      self->setRecoveringFromStreamingFallback(false);
                      self->setBuffering(false);
                  }
                  komai::logging::net()->warn(
                    "failed to retrieve active timeline media {} via matrix-sdk runtime: {}",
                    eventId.toStdString(),
                    error.toStdString());
                  return;
              }

              // Write the cache file atomically, so a failed write never leaves a
              // truncated file behind. Another player may have cached the same file
              // meanwhile (and may hold it open, which blocks replacing it on
              // Windows); that copy is just as good.
              const auto path = filename.filePath();
              if (!QFileInfo::exists(path)) {
                  QSaveFile file(path);
                  const bool saved = file.open(QIODevice::WriteOnly) &&
                                     file.write(*bytes) == bytes->size() && file.commit();
                  if (!saved && !QFileInfo(path).isReadable()) {
                      komai::logging::ui()->warn("Error while saving media to: {}",
                                                 path.toStdString());
                      if (current)
                          self->setBuffering(false);
                      return;
                  }
              }

              if (current)
                  self->playLocalFile(path);
          });
    }).detach();
}

void
MxcMediaProxy::ensureAudioReady()
{
    pausedAudioOutputReleaseTimer_.stop();
    komai::logging::ui()->info("Eagerly creating audio output");
    createAudioOutputIfNeeded();
}

#include "moc_MxcMediaProxy.cpp"
