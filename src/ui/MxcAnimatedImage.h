// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QBuffer>
#include <QMovie>
#include <QObject>
#include <QQuickItem>

// This is an AnimatedImage, that can draw encrypted images
class MxcAnimatedImage : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QObject *roomm READ room WRITE setRoom NOTIFY roomChanged REQUIRED)
    Q_PROPERTY(QString eventId READ eventId WRITE setEventId NOTIFY eventIdChanged)
    // The row's mediaSourceKey: names the exact media to show, which an edit
    // can replace under the same event id. Empty: the event's current media.
    Q_PROPERTY(QString sourceKey READ sourceKey WRITE setSourceKey NOTIFY sourceKeyChanged)
    Q_PROPERTY(
      QString mimeTypeHint READ mimeTypeHint WRITE setMimeTypeHint NOTIFY mimeTypeHintChanged)
    Q_PROPERTY(bool animatable READ animatable NOTIFY animatableChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
    Q_PROPERTY(bool play READ play WRITE setPlay NOTIFY playChanged)
public:
    MxcAnimatedImage(QQuickItem *parent = nullptr)
      : QQuickItem(parent)
    {
        connect(this, &MxcAnimatedImage::eventIdChanged, &MxcAnimatedImage::scheduleDownload);
        connect(this, &MxcAnimatedImage::sourceKeyChanged, &MxcAnimatedImage::scheduleDownload);
        connect(this, &MxcAnimatedImage::roomChanged, &MxcAnimatedImage::scheduleDownload);
        connect(this, &MxcAnimatedImage::mimeTypeHintChanged, &MxcAnimatedImage::scheduleDownload);
        connect(&movie, &QMovie::frameChanged, this, &MxcAnimatedImage::newFrame);
        setFlag(QQuickItem::ItemHasContents);
        setFlag(QQuickItem::ItemObservesViewport);
        // setAcceptHoverEvents(true);
    }

    bool animatable() const { return animatable_; }
    bool loaded() const { return loaded_; }
    bool play() const { return play_; }
    QString eventId() const { return eventId_; }
    QString sourceKey() const { return sourceKey_; }
    QString mimeTypeHint() const { return mimeTypeHint_; }
    QObject *room() const { return room_; }
    void setEventId(QString newEventId)
    {
        if (eventId_ != newEventId) {
            eventId_ = newEventId;
            emit eventIdChanged();
        }
    }
    void setSourceKey(QString sourceKey)
    {
        if (sourceKey_ != sourceKey) {
            sourceKey_ = std::move(sourceKey);
            emit sourceKeyChanged();
        }
    }
    void setMimeTypeHint(QString mimeTypeHint)
    {
        if (mimeTypeHint_ == mimeTypeHint)
            return;

        mimeTypeHint_ = std::move(mimeTypeHint);
        emit mimeTypeHintChanged();
    }
    void setRoom(QObject *room)
    {
        if (room_ != room) {
            room_ = room;
            emit roomChanged();
        }
    }
    void setPlay(bool newPlay);

    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;
    QSGNode *updatePaintNode(QSGNode *oldNode,
                             QQuickItem::UpdatePaintNodeData *updatePaintNodeData) override;

signals:
    void roomChanged();
    void eventIdChanged();
    void sourceKeyChanged();
    void mimeTypeHintChanged();
    void animatableChanged();
    void loadedChanged();
    void playChanged();

private slots:
    void scheduleDownload();
    void newFrame(int frame)
    {
        currentFrame = frame;
        imageDirty   = true;
        if (!clipRect().isEmpty())
            update();
    }

private:
    QObject *room_ = nullptr;
    QString eventId_;
    QString sourceKey_;
    QString mimeTypeHint_;
    bool animatable_ = false;
    bool loaded_     = false;
    QBuffer buffer;
    QMovie movie;
    int currentFrame = 0;
    bool imageDirty  = true;
    bool play_       = true;
    // Hidden items (e.g. in pooled background timelines) keep the movie paused, as
    // an uncached animation would otherwise keep decoding frames nobody sees. Set
    // when the movie should play once the item is shown again; a movie that
    // finished its loops while visible stays finished.
    bool resumeOnShow_      = false;
    quint64 loadGeneration_ = 0;
    bool downloadScheduled_ = false;

    void resetLoad();
    void startDownload();
};
