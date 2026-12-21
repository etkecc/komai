// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtMultimedia
import QtQuick
import cc.etke.komai
import QtQuick.Effects

Item {
    id: content

    property var roomAdapter: null
    required property double proportionalHeight
    required property int originalWidth
    required property int duration
    required property string eventId
    required property string url
    required property string thumbnailUrl
    required property string mimetype

    property double divisor: EventDelegateChooser.isReply ? 10 : 4
    property int tempWidth: originalWidth < 1 ? 400 : originalWidth
    readonly property double safeProportionalHeight: proportionalHeight > 0 ? proportionalHeight : 0.75
    readonly property var roomContext: roomAdapter
        ? roomAdapter
        : (typeof effectiveRoomContext !== "undefined" && effectiveRoomContext)
        ? effectiveRoomContext
        : ((typeof room !== "undefined" && room) ? room : null)

    implicitWidth: Math.round(tempWidth * Math.min((timelineView.height / divisor) / (tempWidth * safeProportionalHeight), 1))
    width: Math.min(parent?.width ?? implicitWidth, implicitWidth)
    height: width * safeProportionalHeight

    MxcMedia {
        id: gifMedia

        roomm: roomContext
        eventId: content.eventId
        mimeTypeHint: content.mimetype
        videoOutput: gifVideoOutput
        skipAudioOutput: true
        muted: true
        volume: 0.0

        onMediaStatusChanged: {
            // Stopping a player while hiding it can report LoadedMedia again.
            if (content.visible
                && (mediaStatus === MediaPlayer.LoadedMedia
                    || mediaStatus === MediaPlayer.BufferedMedia)) {
                gifMedia.loops = MediaPlayer.Infinite;
                gifMedia.play();
            }
        }
    }

    Rectangle {
        id: videoMask

        anchors.fill: videoContainer
        radius: 8
        layer.enabled: true
        visible: false
    }

    Rectangle {
        id: videoContainer

        color: palette.window
        width: parent.width
        height: parent.height
        radius: 8
        layer.enabled: true
        layer.effect: MultiEffect {
            maskEnabled: true
            maskSource: videoMask
        }

        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                if (!roomContext)
                    return;

                if (Settings.timelineMediaOpenVideosExternal) {
                    roomContext.openMedia(content.eventId);
                } else if (typeof roomContext.openMediaOverlay === "function"
                        && roomContext.openMediaOverlay(content.eventId)) {
                    return;
                } else if (roomContext.isActiveMatrixTimelineRoom === true) {
                    TimelineManager.openMediaOverlay(null,
                                                     content.url,
                                                     content.eventId,
                                                     content.originalWidth,
                                                     content.proportionalHeight,
                                                     MtxEvent.VideoMessage,
                                                     content.duration,
                                                     content.thumbnailUrl);
                } else {
                    TimelineManager.openMediaOverlayWithContext(
                        roomContext, content.url, content.eventId,
                        content.originalWidth, content.proportionalHeight,
                        MtxEvent.VideoMessage, content.duration, content.thumbnailUrl,
                        timeline, timelineView);
                }
            }
        }

        Image {
            id: gifThumb
            anchors.fill: parent
            source: content.thumbnailUrl
                ? ((roomContext && roomContext.isActiveMatrixTimelineRoom === true)
                    ? ("image://MxcImage/matrix-timeline:" + content.eventId + "?scale")
                    : (thumbnailUrl.replace("mxc://", "image://MxcImage/") + "?scale" + (roomContext ? "&room=" + roomContext.roomId : "")))
                : "image://colorimage/:/icons/icons/ui/video-file.svg?" + palette.windowText
            asynchronous: true
            fillMode: Image.PreserveAspectFit
            sourceSize.width: Math.min(Komai.desktopAvailableSize.width, content.tempWidth) * Komai.devicePixelRatio
            sourceSize.height: Math.min(Komai.desktopAvailableSize.height, content.tempWidth * content.safeProportionalHeight) * Komai.devicePixelRatio

            VideoOutput {
                id: gifVideoOutput

                visible: true
                clip: true
                anchors.fill: parent
                fillMode: VideoOutput.PreserveAspectFit
                orientation: gifMedia.orientation
            }
        }
    }

    // A room kept in the background timeline pool stays hidden but alive. Its
    // players would keep their decoders and decoder threads, so release them
    // while hidden and load the clip again when shown. Rows waiting in the
    // timeline's reuse pool are hidden too.
    onVisibleChanged: {
        if (visible)
            gifMedia.startDownload();
        else
            gifMedia.killPlayback();
    }
    Component.onCompleted: {
        if (visible)
            gifMedia.startDownload();
    }
    Component.onDestruction: gifMedia.killPlayback()
}
