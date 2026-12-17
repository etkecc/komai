// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Window
import cc.etke.komai

TimelineEvent {
    id: wrapper

    width: chat ? chat.delegateMaxWidth : 0
    anchors.horizontalCenter: parent ? parent.horizontalCenter : undefined

    required property var day
    required property bool isSender
    required property int index
    property var previousMessageDay: (!room && previewData && previewData.previousDay !== undefined)
        ? previewData.previousDay
        : previousModelData(index + 1, room ? Room.Day : "day", 0)
    property var previousMessageTimestamp: (!room && previewData && previewData.previousTimestamp !== undefined)
        ? previewData.previousTimestamp
        : previousModelData(index + 1, room ? Room.Timestamp : "timestamp", new Date(0))
    property bool previousMessageIsStateEvent: (!room && previewData && previewData.previousIsStateEvent !== undefined)
        ? previewData.previousIsStateEvent
        : previousModelData(index + 1, room ? Room.IsStateEvent : "isStateEvent", true)
    property string previousMessageUserId: (!room && previewData && previewData.previousUserId !== undefined)
        ? previewData.previousUserId
        : previousModelData(index + 1, room ? Room.UserId : "userId", "")

    required property date timestamp
    required property string userId
    required property string userName
    required property string threadId
    // Transaction ID for local echoes. Empty for remote (server-confirmed) events.
    // `isLocalEcho` flags items that never got a real event_id — these must not be
    // routed through handlers that expect a Matrix event id (redact, reply, edit, ...).
    property string transactionId: ""
    property bool isLocalEcho: false
    // Human-readable SDK error for failed local echoes (from
    // `EventSendState::SendingFailed.error`). Empty otherwise.
    property string sendError: ""
    // Whether matrix-sdk marked the failure as transient and worth retrying
    // via `SendHandle::unwedge()`. Meaningful only while `status == Failed`.
    property bool isRecoverable: false
    // The real Matrix event_id. Empty for local echoes, whereas `eventId` (used by
    // EventDelegateChooser for content lookup) falls back to the row's `itemId`
    // so the bubble can still render. Action handlers MUST use `realEventId`
    // (and/or `transactionId`) — never `eventId` directly — to avoid sending a
    // matrix-sdk-ui `unique_id` through paths that expect a Matrix event_id.
    property string realEventId: ""
    required property bool isThreadRoot
    property int threadReplyCount: 0
    required property int userPowerlevel
    required property bool isEdited
    required property bool isEncrypted
    required property var reactions
    required property int status
    required property int trustlevel
    // Per-message shield from matrix-sdk-ui's `get_shield(false)`; see
    // `crypto::MessageShield`. ShieldNone (= 0, the default) is the
    // "no warning" state.
    property int messageShield: Crypto.ShieldNone
    // Rust-side item_kind (e.g. "message", "unable_to_decrypt"). Used by
    // the metadata row to suppress the shield for UTDs.
    property string typeString: ""
    required property int notificationlevel
    required property int type
    required property bool isEditable
    required property bool isHiddenEvent

    required property QtObject messageContextMenu
    required property QtObject replyContextMenu
    required property Item messageActions
    property bool metadataActionsEnabled: true
    property Item keyboardActionAnchorItem: null
    readonly property int delegateContainerHeight: (typeof timelineView !== "undefined" && timelineView && timelineView.height > 0)
        ? timelineView.height
        : Screen.height
    // Room context for color coding.  roomIdForColorCoding is the primary
    // input; roomForColorCoding is only needed for the preview-room member
    // count lookup (the "!timeline-preview:" branch in resolveUserColor).
    readonly property var roomForColorCoding: (previewData && previewData.room) || roomAdapter || room || null
    readonly property string roomIdForColorCoding: chatRoot && chatRoot.activeRoomId
        ? String(chatRoot.activeRoomId)
        : (roomForColorCoding ? String(roomForColorCoding.roomId || "") : "")
    readonly property bool focusedInView: !!chatRoot && !!wrapper.eventId && chatRoot.focusedEventId === wrapper.eventId
    readonly property bool selectedInView: !!chatRoot && !!wrapper.eventId
        && chatRoot.selectedEventIds
        && chatRoot.selectedEventIds.indexOf(wrapper.eventId) >= 0
    readonly property bool mirrored: Qt.application.layoutDirection === Qt.RightToLeft

    property var chatRoot: null
    property var hoverDismissTimerRef: null
    property string registeredEventId: ""
    property int _delegateGeneration: chatRoot ? chatRoot.delegateRegistrationGeneration : 0
    on_DelegateGenerationChanged: {
        if (registeredEventId.length > 0 && chatRoot)
            chatRoot.registerVisibleDelegate(registeredEventId, wrapper);
    }
    readonly property color themeWindowColor: (Komai.colors && Komai.colors.window !== undefined)
        ? Komai.colors.window
        : palette.window
    readonly property color themeBaseColor: (Komai.colors && Komai.colors.base !== undefined)
        ? Komai.colors.base
        : palette.base
    readonly property int timelineColorRevision: TimelineManager.colorRevision

    property int oneHour: 60 * 60 * 1000
    property bool showSection: Settings.timelineDateDividersEnabled
        && (wrapper.previousMessageDay !== wrapper.day || wrapper.timestamp - wrapper.previousMessageTimestamp > oneHour)
    readonly property bool startsNewMessageGroup: wrapper.previousMessageUserId !== wrapper.userId
        || wrapper.showSection
        || wrapper.previousMessageIsStateEvent !== wrapper.isStateEvent
    readonly property bool hasRoom: wrapper.room !== null
    readonly property bool messageIsRightAligned: {
        switch (Settings.timelineMessagesLayoutPositioning) {
        case Settings.TimelineMessagesLayoutPositioning.AllLeft:
            return false;
        case Settings.TimelineMessagesLayoutPositioning.AllRight:
            return true;
        case Settings.TimelineMessagesLayoutPositioning.Adaptive:
            // Above the breakpoint, fold to the reading-direction leading edge
            // (left in LTR, right in RTL) so participants are not separated by
            // a wide horizontal gap. Below it, behave like OpposingBySender.
            if (wrapper.width >= Settings.timelineMessagesLayoutAdaptivePositioningBreakpointPx)
                return wrapper.mirrored;
            return wrapper.mirrored ? !wrapper.isSender : wrapper.isSender;
        case Settings.TimelineMessagesLayoutPositioning.OpposingBySender:
        default:
            return wrapper.mirrored ? !wrapper.isSender : wrapper.isSender;
        }
    }

    function roleNameForPreview(role) {
        switch (role) {
        case Room.Day:
            return "day";
        case Room.Timestamp:
            return "timestamp";
        case Room.IsStateEvent:
            return "isStateEvent";
        case Room.UserId:
            return "userId";
        default:
            return "";
        }
    }

    function roleValueForName(roleName) {
        switch (roleName) {
        case "day":
            return Room.Day;
        case "timestamp":
            return Room.Timestamp;
        case "isStateEvent":
            return Room.IsStateEvent;
        case "isHiddenEvent":
            return Room.IsHiddenEvent;
        case "userId":
            return Room.UserId;
        default:
            return -1;
        }
    }

    function effectiveBackgroundColor(backgroundColor, fallbackColor) {
        if (backgroundColor !== undefined && backgroundColor !== null)
            return backgroundColor;
        if (fallbackColor !== undefined && fallbackColor !== null)
            return fallbackColor;
        return themeBaseColor;
    }

    function resolveUserColor(targetUserId, backgroundColor) {
        const _revision = timelineColorRevision;
        const resolvedBackgroundColor = effectiveBackgroundColor(backgroundColor, themeBaseColor);
        if (roomIdForColorCoding.length > 0) {
            if (roomIdForColorCoding.startsWith("!timeline-preview:")
                    && roomForColorCoding
                    && roomForColorCoding.roomMemberCount !== undefined) {
                return TimelineManager.previewRoomUserColor(
                            roomIdForColorCoding,
                            targetUserId,
                            resolvedBackgroundColor,
                            Number(roomForColorCoding.roomMemberCount),
                            Settings.timelineUserColorCodingPolicy);
            }
            return TimelineManager.roomUserColor(
                        roomIdForColorCoding,
                        targetUserId,
                        resolvedBackgroundColor,
                        Settings.timelineUserColorCodingPolicy);
        }

        return TimelineManager.userColor(targetUserId, resolvedBackgroundColor);
    }

    function resolveUserBubblePalette(targetUserId, backgroundColor) {
        const _revision = timelineColorRevision;
        const resolvedBackgroundColor = effectiveBackgroundColor(backgroundColor, themeBaseColor);
        if (roomIdForColorCoding.length > 0) {
            if (roomIdForColorCoding.startsWith("!timeline-preview:")
                    && roomForColorCoding
                    && roomForColorCoding.roomMemberCount !== undefined) {
                return TimelineManager.previewRoomUserBubblePalette(
                            roomIdForColorCoding,
                            targetUserId,
                            resolvedBackgroundColor,
                            Number(roomForColorCoding.roomMemberCount),
                            Settings.timelineUserColorCodingPolicy);
            }
            return TimelineManager.roomUserBubblePalette(
                        roomIdForColorCoding,
                        targetUserId,
                        resolvedBackgroundColor,
                        Settings.timelineUserColorCodingPolicy);
        }

        return TimelineManager.userBubblePalette(targetUserId, resolvedBackgroundColor);
    }

    function modelRowHidden(row) {
        if (row < 0 || row >= chat.count || !chat.model)
            return false;

        if (typeof chat.model.dataByIndex === "function") {
            const value = chat.model.dataByIndex(row, Room.IsHiddenEvent);
            return Boolean(value);
        }

        if (typeof chat.model.get === "function") {
            const entry = chat.model.get(row);
            const source = (entry && entry.modelData !== undefined) ? entry.modelData
                            : (entry && entry.model !== undefined) ? entry.model
                            : entry;
            return source && source.isHiddenEvent !== undefined ? Boolean(source.isHiddenEvent) : false;
        }

        if (Array.isArray(chat.model)) {
            const entry = chat.model[row];
            const source = (entry && entry.modelData !== undefined) ? entry.modelData
                            : (entry && entry.model !== undefined) ? entry.model
                            : entry;
            return source && source.isHiddenEvent !== undefined ? Boolean(source.isHiddenEvent) : false;
        }

        return false;
    }

    function previousVisibleModelRow(row) {
        for (let candidateRow = row; candidateRow >= 0 && candidateRow < chat.count; candidateRow += 1) {
            if (!modelRowHidden(candidateRow))
                return candidateRow;
        }

        return -1;
    }

    function previousModelData(row, roleOrName, fallback) {
        if (row < 0 || row >= chat.count || !chat.model)
            return fallback;

        const visibleRow = previousVisibleModelRow(row);
        if (visibleRow < 0)
            return fallback;

        const roleName = typeof roleOrName === "string" ? roleOrName : roleNameForPreview(roleOrName);
        if (!roleName)
            return fallback;

        if (typeof chat.model.dataByIndex === "function") {
            const role = typeof roleOrName === "number" ? roleOrName : roleValueForName(roleName);
            if (role >= 0) {
                const value = chat.model.dataByIndex(visibleRow, role);
                if (value !== undefined && value !== null)
                    return value;
            }
            return fallback;
        }

        if (typeof chat.model.get === "function") {
            const entry = chat.model.get(visibleRow);
            const source = (entry && entry.modelData !== undefined) ? entry.modelData
                            : (entry && entry.model !== undefined) ? entry.model
                            : entry;
            if (source && source[roleName] !== undefined)
                return source[roleName];
        }

        if (Array.isArray(chat.model)) {
            const entry = chat.model[visibleRow];
            const source = (entry && entry.modelData !== undefined) ? entry.modelData
                            : (entry && entry.model !== undefined) ? entry.model
                            : entry;
            if (source && source[roleName] !== undefined)
                return source[roleName];
        }

        return fallback;
    }

    function registerDelegate(eventIdToRegister) {
        if (!chatRoot || !eventIdToRegister || typeof chatRoot.registerVisibleDelegate !== "function")
            return;

        chatRoot.registerVisibleDelegate(eventIdToRegister, wrapper);
    }

    function unregisterDelegate(eventIdToUnregister) {
        if (!chatRoot || !eventIdToUnregister || typeof chatRoot.unregisterVisibleDelegate !== "function")
            return;

        chatRoot.unregisterVisibleDelegate(eventIdToUnregister, wrapper);
    }

    function updateDelegateRegistration() {
        const nextEventId = eventId ? String(eventId) : "";
        if (registeredEventId === nextEventId)
            return;

        if (chatRoot && registeredEventId.length > 0 && nextEventId.length > 0
                && typeof chatRoot.replaceTrackedEventId === "function")
            chatRoot.replaceTrackedEventId(registeredEventId, nextEventId);

        unregisterDelegate(registeredEventId);
        registeredEventId = nextEventId;
        registerDelegate(registeredEventId);
    }

    function openMessageActions(pin, anchorItem, activationMode) {
        if (!anchorItem)
            return;

        if (hoverDismissTimerRef)
            hoverDismissTimerRef.stop();

        const resolvedActivationMode = activationMode !== undefined
            ? activationMode
            : (pin ? "button" : "hover");

        messageActions.model = wrapper;
        messageActions.attached = wrapper;
        messageActions.activationMode = resolvedActivationMode;
        messageActions.anchorItem = anchorItem;
        messageActions.positioned = false;

        // Positioning needs a deferred pass because message action intrinsic size is only
        // reliable after the control becomes visible and finishes a layout pass.
        // On first show after app startup, immediate mapToItem/implicitWidth reads can use
        // partial geometry and place the bar outside the visible viewport.
        Qt.callLater(function() {
            wrapper.repositionMessageActions(anchorItem, resolvedActivationMode, 0);
        });
    }

    function openKeyboardMessageActions() {
        if (!keyboardActionAnchorItem)
            return;

        openMessageActions(false, keyboardActionAnchorItem, "keyboard");
    }

    function repositionMessageActions(anchorItem, activationMode, attempt) {
        if (!anchorItem)
            return;

        if (attempt === undefined)
            attempt = 0;

        if (activationMode === undefined || activationMode === null || activationMode === "")
            activationMode = messageActions.activationMode;

        // Give the popup a few frames to settle before forcing coordinates.
        if (attempt > 60)
            return;

        var nextAttempt = attempt + 1;

        var actionsParent = messageActions.parent ? messageActions.parent : chat.contentItem;
        if (!actionsParent) {
            Qt.callLater(function () { wrapper.repositionMessageActions(anchorItem, activationMode, nextAttempt); });
            return;
        }

        var pos = anchorItem.mapToItem(actionsParent, 0, 0);
        var wrapperPos = wrapper.mapToItem(actionsParent, 0, 0);
        var barW = messageActions.implicitWidth;
        var barH = messageActions.implicitHeight;
        var chatWidth = chat.width;
        var chatHeight = chat.height;

        // If intrinsic size is not ready yet, retry on the next frame.
        // If target view metrics are still zero (e.g. very first frame), retry as well.
        if (barW <= 0 || barH <= 0 || chatWidth <= 0 || chatHeight <= 0) {
            // Keep retrying until the control resolves its intrinsic size; we need
            // a stable width/height before showing to avoid a first-run clipped draw.
            Qt.callLater(function () { wrapper.repositionMessageActions(anchorItem, activationMode, nextAttempt); });
            return;
        }

        // Y: bar opens upward from anchor top.
        // Use chat.contentY/height as the source of truth for visible viewport
        // bounds in content-item coordinates to avoid transform/sign surprises.
        var viewportTop = actionsParent === chat.contentItem ? chat.contentY : 0;
        var viewportBottom = viewportTop + chatHeight;
        var targetY = pos.y - barH;
        messageActions.y = Math.max(viewportTop, Math.min(targetY, viewportBottom - barH));

        // X: compute message bounds first, then clamp final X to viewport width as a final safety.
        // (chat coordinates are stable here because the bar stays in chat.contentItem.)
        var viewportLeft = 0;
        var viewportRight = chatWidth;

        var leftBound = wrapperPos.x + Komai.paddingLarge;
        var rightBound = wrapperPos.x + wrapper.width - Komai.paddingLarge;
        var minX = leftBound;
        var maxX = rightBound - barW;
        if (maxX < minX) {
            // If the bar is wider than the message wrapper, clamping to wrapper
            // bounds forces it to the left edge. Fall back to viewport bounds so
            // pinned positioning still tracks the clicked action button.
            minX = viewportLeft;
            maxX = viewportRight - barW;
        }
        if (activationMode === "button") {
            // X (button mode): center on anchor, clamped to delegate bounds
            var centerX = pos.x + anchorItem.width / 2 - barW / 2;
            messageActions.x = Math.max(minX, Math.min(centerX, maxX));
        } else {
            // X (hover mode): align to message side
            messageActions.x = wrapper.messageIsRightAligned ? maxX : minX;
        }

        // Extra safety clamp in case width calculations drift during the first few frames.
        messageActions.x = Math.max(viewportLeft, Math.min(messageActions.x, viewportRight - barW));
        messageActions.positioned = true;

    }

    function isHoverActionsEnabled() {
        return Settings.timelineMessageActionsActivationPolicy === Settings.TimelineMessageActionsActivationPolicy.OnHover;
    }

    function isUnpinnedActionBarAttached() {
        return messageActions.attached === wrapper && messageActions.activationMode === "hover";
    }

    function handleMessageHoverChanged(isHovered, anchorItem) {
        if (!isHoverActionsEnabled() || messageActions.activationMode === "keyboard")
            return;

        if (isHovered) {
            if (hoverDismissTimerRef)
                hoverDismissTimerRef.stop();
            openMessageActions(false, anchorItem, "hover");
        } else if (isUnpinnedActionBarAttached() && hoverDismissTimerRef) {
            hoverDismissTimerRef.restart();
        }
    }

    function handleHoverDismissTimerTriggered(isHovered) {
        if (!isHoverActionsEnabled() || messageActions.activationMode === "keyboard")
            return;
        if (!isUnpinnedActionBarAttached())
            return;
        if (isHovered || messageActions.hovered)
            return;
        messageActions.dismiss();
    }

    function togglePinnedMessageActions(anchorItem) {
        if (wrapper.isStateEvent
                && Settings.timelineMessageActionsActivationPolicy === Settings.TimelineMessageActionsActivationPolicy.ActionsButton) {
            const chatRootRef = messageContextMenu && messageContextMenu.chatRoot ? messageContextMenu.chatRoot : null;
            if (chatRootRef && typeof chatRootRef.openMessageActionsDialog === "function") {
                const copyText = (main && main.copyText !== undefined && main.copyText !== null) ? String(main.copyText) : "";
                chatRootRef.openMessageActionsDialog(realEventId, threadId, type, isSender, isEncrypted, isEditable, "", copyText, null, null, transactionId);
                return;
            }
        }

        if (messageActions.pinned && messageActions.attached === wrapper)
            messageActions.dismiss();
        else
            openMessageActions(true, anchorItem, "button");
    }

    function openMessageContextMenu(hoveredLink, copyText, anchorScenePos) {
        // Pass `realEventId` (empty for local echoes) to the context menu as
        // `eventId`, not the lookup-key `eventId` which may hold the row's
        // `itemId` fallback. The menu's action handlers feed this value
        // straight to Rust handlers that parse it as a Matrix event_id.
        //
        // `anchorScenePos` is the press point in scene coords captured by the
        // calling TapHandler. Threading it through to `show()` lets the menu
        // open at the right-click site even when `QCursor::pos()` is unusable
        // (Wayland native popups have surfaced this with no-args `popup()`
        // mapping to (0,0) of the menu's parent).
        //
        // A text selection inside this message's body or caption is handed
        // over too, so the menu can offer the actions for the fragment. Only
        // this message's own selection counts: one in another message is
        // cleared when the menu takes focus.
        const selection = (main && typeof main.textSelection === "function")
            ? main.textSelection()
            : null;
        messageContextMenu.show(
            realEventId,
            threadId,
            type,
            isSender,
            isEncrypted,
            isEditable,
            isStateEvent,
            hoveredLink,
            copyText,
            null,
            wrapper,
            roomModelOverride,
            transactionId,
            anchorScenePos,
            selection);
    }

    function resolveReplyLink(replyDelegate, x, y, quoteLineWidth, replyHeaderHeight) {
        if (!replyDelegate || !replyDelegate.linkAt)
            return "";
        return replyDelegate.linkAt(x - quoteLineWidth - Komai.paddingSmall, y - replyHeaderHeight);
    }

    function openReplyContextMenu(replyDelegate, replyTo, x, y, quoteLineWidth, replyHeaderHeight) {
        const copyText = replyDelegate ? (replyDelegate.copyText ?? "") : "";
        replyContextMenu.show(copyText, resolveReplyLink(replyDelegate, x, y, quoteLineWidth, replyHeaderHeight), replyTo);
    }

    function handleMouseSelectionToggle() {
        if (!chatRoot || typeof chatRoot.handleMouseSelectionToggle !== "function")
            return;

        chatRoot.handleMouseSelectionToggle(eventId);
    }

    function handleMouseSelectionRangeTo() {
        if (!chatRoot || typeof chatRoot.handleMouseSelectionRangeTo !== "function")
            return;

        chatRoot.handleMouseSelectionRangeTo(eventId);
    }

    function handleDragSelectBegan(modifiers) {
        if (!chatRoot || typeof chatRoot.dragSelectGestureBegan !== "function")
            return;
        chatRoot.dragSelectGestureBegan(eventId, Number(modifiers || 0));
    }

    function handleDragSelectMoved(scenePos) {
        if (!chatRoot || typeof chatRoot.dragSelectGestureMoved !== "function")
            return;
        chatRoot.dragSelectGestureMoved(eventId, scenePos, wrapper.main);
    }

    function handleDragSelectEnded() {
        if (!chatRoot || typeof chatRoot.dragSelectGestureEnded !== "function")
            return;
        chatRoot.dragSelectGestureEnded();
    }

    function avatarImageUrl(userId) {
        if (room)
            return room.avatarUrl(userId).replace("mxc://", "image://MxcImage/");

        const currentUser = Komai.currentUser;
        if (currentUser && currentUser.userid == userId) {
            const currentAvatarUrl = currentUser.avatarUrl ? String(currentUser.avatarUrl) : "";
            if (currentAvatarUrl.length > 0)
                return currentAvatarUrl.replace("mxc://", "image://MxcImage/");
        }

        const previewAvatarUrl = (previewData && previewData.avatarUrl) ? String(previewData.avatarUrl) : "";
        if (previewAvatarUrl.length > 0)
            return previewAvatarUrl.replace("mxc://", "image://MxcImage/");

        return "";
    }

    onEventIdChanged: updateDelegateRegistration()
    Component.onCompleted: updateDelegateRegistration()
    Component.onDestruction: unregisterDelegate(registeredEventId)
}
