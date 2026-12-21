// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MxcAnimatedImage.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QPointer>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSaveFile>
#include <QTimer>

#include "logging/Logging.h"
#include "matrix/backend/MatrixBackendRuntimeService.h"
#include "profile/Paths.h"
#include "providers/InflightMediaFetches.h"
#include "settings/ui/facade/UserSettingsPage.h"
#include "ui/MainWindow.h"
#include "utils/MimeTypes.h"

#include <thread>

namespace {
uint64_t
currentMatrixRuntimeHandleId()
{
    const auto *mainWindow = MainWindow::instance();
    return mainWindow ? mainWindow->matrixBackendHandleId() : 0;
}

QString
roomContextRoomId(QObject *roomContext)
{
    return roomContext ? roomContext->property("roomId").toString().trimmed() : QString{};
}

QString
matrixRuntimeMediaCacheKey(const QString &roomId, const QString &itemId)
{
    const auto digest =
      QCryptographicHash::hash((roomId + u':' + itemId).toUtf8(), QCryptographicHash::Sha256)
        .toHex();
    return QString::fromUtf8(digest);
}
}

void
MxcAnimatedImage::scheduleDownload()
{
    // eventId, room and mimeTypeHint usually change together (delegate creation or
    // reuse, gallery navigation) and in no set order. Drop the old media right
    // away, but load once, with all of them.
    resetLoad();
    if (downloadScheduled_)
        return;
    downloadScheduled_ = true;
    QMetaObject::invokeMethod(
      this,
      [this] {
          downloadScheduled_ = false;
          startDownload();
      },
      Qt::QueuedConnection);
}

void
MxcAnimatedImage::resetLoad()
{
    // The same item can be rebound to a different event, and stale "loaded" state
    // would wrongly hide the static fallback.
    const bool wasLoaded = loaded_;
    loaded_              = false;
    if (wasLoaded)
        emit loadedChanged();
    // Downloads and the deferred decode setup outlive a rebind to another event
    // (delegate reuse); each step checks that its load is still the current one.
    ++loadGeneration_;

    movie.stop();
    movie.setDevice(nullptr);
    if (buffer.isOpen())
        buffer.close();
    buffer.setData({});
}

void
MxcAnimatedImage::startDownload()
{
    if (eventId_.isEmpty())
        return;

    const auto roomId = roomContextRoomId(room_);

    QByteArray mimeType = mimeTypeHint_.trimmed().toUtf8();

    if (mimeType.isEmpty())
        return;

    static const auto formats = QMovie::supportedFormats();
    const bool animatable     = formats.contains(mimeType.split('/').back());
    if (animatable_ != animatable) {
        animatable_ = animatable;
        emit animatableChanged();
    }

    if (!animatable)
        return;

    QString suffix = komai::mime_types::preferredSuffix(mimeType);
    QFileInfo filename(
      QFileInfo(app_paths::cache::mediaFileForMxc(UserSettings::instance()->profile(),
                                                  matrixRuntimeMediaCacheKey(roomId, eventId_),
                                                  suffix,
                                                  roomId)));
    if (QDir::cleanPath(filename.filePath()) != filename.filePath()) {
        komai::logging::net()->warn("Media cache path '{}' is not safe, not downloading file",
                                    filename.filePath().toStdString());
        return;
    }

    QDir().mkpath(filename.path());

    QPointer<MxcAnimatedImage> self = this;
    const auto generation           = loadGeneration_;

    auto processBuffer = [this, mimeType, self, generation](QIODevice &device) {
        if (!self)
            return;

        try {
            if (buffer.isOpen()) {
                movie.stop();
                movie.setDevice(nullptr);
                buffer.close();
            }

            buffer.setData(device.readAll());
            buffer.open(QIODevice::ReadOnly);
            buffer.reset();
        } catch (const std::exception &e) {
            komai::logging::net()->error("Failed to setup animated image buffer: {}", e.what());
        }

        QTimer::singleShot(0, this, [this, mimeType, self, generation] {
            if (!self || loadGeneration_ != generation)
                return;

            komai::logging::ui()->info("Preparing animated media buffer with size: {}, {}",
                                       buffer.bytesAvailable(),
                                       buffer.isOpen());
            // Don't trust event MIME blindly: some events advertise one format while
            // bytes are a different valid image format (e.g. webp metadata with PNG bytes).
            const auto declaredFormat = mimeType.split('/').back();
            const auto detectedFormat = QImageReader::imageFormat(&buffer);
            buffer.reset();

            if (!detectedFormat.isEmpty() && declaredFormat != detectedFormat) {
                komai::logging::ui()->warn(
                  "Media format mismatch for event '{}': declared='{}' detected='{}'",
                  eventId_.toStdString(),
                  declaredFormat.toStdString(),
                  detectedFormat.toStdString());

                // The static Image path is more robust for mismatched metadata/content,
                // so prefer it over attempting animated rendering with uncertain format.
                movie.stop();
                movie.setDevice(nullptr);
                const bool loadedStateChanged = loaded_;
                loaded_                       = false;
                if (loadedStateChanged)
                    emit loadedChanged();
                update();
                return;
            }

            // Frames are decoded at the item size once it has one. Only otherwise ask
            // the reader for the native size: for GIF that scans the whole stream.
            const bool hasItemSize = height() != 0 && width() != 0;
            QSize frameSize;
            if (!hasItemSize) {
                frameSize = QImageReader(&buffer, detectedFormat).size();
                buffer.reset();
            }

            if (!detectedFormat.isEmpty())
                movie.setFormat(detectedFormat);
            movie.setDevice(&buffer);

            if (hasItemSize) {
                movie.setScaledSize(this->size().toSize());
                frameSize = movie.scaledSize();
            }
            // CacheAll keeps every decoded frame resident, which spares re-decoding on
            // each loop but costs frames x width x height x 4 bytes. The compressed
            // size says little about that, so estimate it; longer or larger animations
            // (or of unknown cost) are decoded on the fly.
            constexpr qint64 kCacheAllMaxDecodedBytes = 16LL * 1024 * 1024;
            const qint64 decodedBytes =
              qint64(movie.frameCount()) * frameSize.width() * frameSize.height() * 4;
            movie.setCacheMode(decodedBytes <= 0 || decodedBytes > kCacheAllMaxDecodedBytes
                                 ? QMovie::CacheNone
                                 : QMovie::CacheAll);
            // Decode frame 0 up front. If that fails (despite the MIME type claiming
            // the media is animatable), report not-loaded so QML falls back to the
            // regular static Image path. Only the frame number tells: jumpToFrame()
            // reports success either way, and currentImage() keeps the previous
            // movie's frame.
            bool canRenderMovie = movie.isValid();
            if (canRenderMovie) {
                movie.jumpToFrame(0);
                canRenderMovie = movie.currentFrameNumber() == 0;
            }

            // Keep static media on the regular Image path to avoid unnecessary QMovie usage.
            if (canRenderMovie && movie.frameCount() == 1)
                canRenderMovie = false;

            resumeOnShow_ = false;
            if (!canRenderMovie) {
                komai::logging::ui()->warn(
                  "Animated media decode failed for event '{}', falling back to static image",
                  eventId_.toStdString());
                movie.stop();
                movie.setDevice(nullptr);
            } else if (play_) {
                // Unpausing keeps frame 0 on screen for its delay; start() would
                // advance to frame 1 right away.
                if (isVisible())
                    movie.setPaused(false);
                else
                    resumeOnShow_ = true;
            }

            const bool loadedStateChanged = loaded_ != canRenderMovie;
            loaded_                       = canRenderMovie;
            if (loadedStateChanged)
                emit loadedChanged();
            update();
        });
    };

    const auto filenamePath = filename.filePath();

    auto processData = [processBuffer, filenamePath, self](QByteArray data) mutable {
        if (!self)
            return;

        try {
            // Atomic, so the cache never holds a truncated file that later
            // loads (or save/open/copy) would take as the complete one.
            QSaveFile file(filenamePath);
            if (!(file.open(QIODevice::WriteOnly) && file.write(data) == data.size() &&
                  file.commit()))
                komai::logging::ui()->warn("Error while saving animated media to: {}",
                                           filenamePath.toStdString());

            QBuffer buf(&data);
            buf.open(QIODevice::ReadOnly);
            processBuffer(buf);
        } catch (const std::exception &e) {
            komai::logging::ui()->warn("Error while saving animated media to cache: {}", e.what());
        }
    };

    if (filename.isReadable()) {
        QFile f(filename.filePath());
        if (f.open(QIODevice::ReadOnly)) {
            processBuffer(f);
            return;
        }
    }

    const auto handleId = currentMatrixRuntimeHandleId();
    if (handleId == 0) {
        komai::logging::ui()->warn(
          "Cannot fetch matrix-sdk animated media for event '{}' without an "
          "active runtime handle",
          eventId_.toStdString());
        return;
    }

    auto deliver = [eventId = eventId_, self, generation, processData = std::move(processData)](
                     const std::optional<QByteArray> &bytes, const QString &error) {
        if (!bytes.has_value()) {
            komai::logging::net()->warn(
              "Failed to retrieve active timeline animated media '{}': {}",
              eventId.toStdString(),
              error.toStdString());
            return;
        }

        // Runs on a worker thread: hand over through the application object and
        // check the item there, on the GUI thread, where it can't be destroyed
        // concurrently.
        QMetaObject::invokeMethod(qApp, [self, generation, processData, data = *bytes]() mutable {
            if (!self || self->loadGeneration_ != generation)
                return;

            processData(std::move(data));
        });
    };

    // The media overlay's still image may already be fetching the same full file.
    const auto fetchKey = komai::media::inflightFetchKey(handleId, eventId_, 0, 0, false);
    if (komai::media::inflightByteFetches().attach(fetchKey, deliver))
        return;

    std::thread([handleId, eventId = eventId_, deliver = std::move(deliver)] {
        const auto context = komai::matrix_backend::blockingCallContext();
        QString error;
        // Full-file fetch with progress reporting, so the media overlay can
        // show a download percentage for large animated images too.
        const auto bytes =
          komai::MatrixBackendRuntimeService::fetchActiveRoomTimelineMediaContentWithProgress(
            context, handleId, eventId, &error);
        deliver(bytes, error);
    }).detach();
}

void
MxcAnimatedImage::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);

    if (newGeometry.size() != oldGeometry.size()) {
        if (height() != 0 && width() != 0) {
            QSizeF r = movie.scaledSize();
            r.scale(newGeometry.size(), Qt::KeepAspectRatio);
            movie.setScaledSize(r.toSize());
            imageDirty = true;
            update();
        }
    }
}

void
MxcAnimatedImage::setPlay(bool newPlay)
{
    if (play_ == newPlay)
        return;

    play_ = newPlay;
    // loaded_ means an animated movie is installed. Asking the movie for its
    // frameCount() instead can rescan the whole GIF after a loop.
    if (!loaded_) {
        movie.jumpToFrame(0);
        movie.setPaused(true);
    } else if (!play_) {
        resumeOnShow_ = false;
        movie.setPaused(true);
    } else if (isVisible()) {
        movie.setPaused(false);
    } else {
        resumeOnShow_ = true;
    }
    emit playChanged();
}

void
MxcAnimatedImage::itemChange(ItemChange change, const ItemChangeData &value)
{
    QQuickItem::itemChange(change, value);

    if (change != ItemVisibleHasChanged || !loaded_)
        return;

    if (!isVisible()) {
        if (movie.state() == QMovie::Running) {
            movie.setPaused(true);
            resumeOnShow_ = true;
        }
    } else if (resumeOnShow_) {
        resumeOnShow_ = false;
        movie.setPaused(false);
    }
}

QSGNode *
MxcAnimatedImage::updatePaintNode(QSGNode *oldNode, QQuickItem::UpdatePaintNodeData *)
{
    if (!imageDirty)
        return oldNode;

    // If the image is offscreen, just return the old node (if it exists) to save on animation CPU
    // use. Don't return null here, or you will never be called again.
    if (clipRect().isEmpty() && oldNode)
        return oldNode;

    imageDirty      = false;
    QSGImageNode *n = static_cast<QSGImageNode *>(oldNode);
    if (!n) {
        n = window()->createImageNode();
        n->setOwnsTexture(true);
        // n->setFlags(QSGNode::OwnedByParent | QSGNode::OwnsGeometry |
        // GSGNode::OwnsMaterial);
        n->setFlags(QSGNode::OwnedByParent);
    }

    auto img = movie.currentImage();
    n->setSourceRect(img.rect());
    if (!img.isNull())
        n->setTexture(window()->createTextureFromImage(std::move(img)));
    else {
        delete n;
        return nullptr;
    }

    QSizeF r = img.size();
    r.scale(size(), Qt::KeepAspectRatio);

    n->setRect((width() - r.width()) / 2, (height() - r.height()) / 2, r.width(), r.height());
    n->setFiltering(QSGTexture::Linear);
    n->setMipmapFiltering(QSGTexture::None);

    return n;
}

#include "moc_MxcAnimatedImage.cpp"
