// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls
import cc.etke.komai

Menu {
    id: messageContextMenuRoot

    required property var chatRoot
    required property var emojiPopup
    required property var filteredTimelineModel
    property var roomModel: null
    property var actionMessageModel: null
    property var actionRoomModel: null
    property string eventId
    property string transactionId
    property int eventType
    property bool isEditable
    property bool isEncrypted
    property bool isSender
    property bool isStateEvent
    property string link
    // The whole message text ("Copy" / "Copy message").
    property string text
    // A text selection inside this message that the menu acts on (see
    // show()). `quoteText` is what "Reply with quote" may show to others:
    // hidden spoilers are left out of it.
    property string selectedText
    property string quoteText
    readonly property bool hasSelection: selectedText.length > 0
    // The item holding the selection (the message body or a media caption).
    // While the menu is open it keeps the selection although the menu has
    // taken focus; see holdSelection()/releaseSelection().
    property Item selectionOwner: null
    property bool selectionOwnerWasPersistent: false
    property string threadId
    // Derived: true when this menu targets a local echo (no server event_id yet,
    // only a transaction id). Most actions (reply, edit, pin, ...) require a real
    // event id and must be hidden for these rows.
    readonly property bool isLocalEcho: (!eventId || eventId.length === 0)
        && transactionId.length > 0
    property Item popupAnchorItem: null
    property Item lastClosedAnchorItem: null
    property string lastClosedEventId: ""
    property double lastClosedAtMs: 0
    property int closedReuseIgnoreMs: 250
    readonly property var effectiveRoomModel: actionRoomModel
        ? actionRoomModel
        : (effectiveMessageModel && effectiveMessageModel.roomModelOverride)
            ? effectiveMessageModel.roomModelOverride
            : roomModel
    readonly property var effectiveMessageModel: actionMessageModel ? actionMessageModel : ({
            "eventId": eventId,
            // Menu callers pass the real event id in via show()'s first arg, so in
            // the non-wrapper fallback it coincides with `eventId`. Wrappers expose
            // `realEventId` distinctly from their lookup-key `eventId`.
            "realEventId": eventId,
            "transactionId": transactionId,
            "isLocalEcho": isLocalEcho,
            "threadId": threadId,
            "type": eventType,
            "isSender": isSender,
            "isEncrypted": isEncrypted,
            "isEditable": isEditable,
            "isStateEvent": isStateEvent
        })
    readonly property bool hasFormattedBody: effectiveRoomModel
        && typeof effectiveRoomModel.dataById === "function"
        && !!effectiveRoomModel.dataById(eventId, Room.HasFormattedBody, false)

    function wasJustClosedFor(eventId_, anchor_) {
        if (!eventId_ || !anchor_)
            return false;

        return lastClosedEventId === eventId_ && lastClosedAnchorItem === anchor_ && (Date.now() - lastClosedAtMs) <= closedReuseIgnoreMs;
    }

    // Opening the menu moves focus into it, which normally clears a text
    // selection (both the litehtml message body and TextEdit captions drop it
    // on focus loss). The owner is asked to keep it for as long as the menu is
    // open, so the user still sees what the selection actions apply to.
    function holdSelection(owner) {
        selectionOwner = owner;
        selectionOwnerWasPersistent = !!owner.persistentSelection;
        owner.persistentSelection = true;
    }

    // Back to the usual rule once the menu is gone: the selection survives only
    // if focus returned to its owner (Qt hands focus back to the previously
    // focused item before `closed` is emitted). If an action or a click moved
    // focus elsewhere, the selection is cleared as any focus loss clears it.
    // `keepOwner` is the item the menu is about to hold again: its selection
    // is the one being opened on, so it must not be cleared in between.
    function releaseSelection(keepOwner) {
        const owner = selectionOwner;
        selectionOwner = null;
        if (!owner)
            return;

        owner.persistentSelection = selectionOwnerWasPersistent;
        if (!selectionOwnerWasPersistent && !owner.activeFocus && owner !== keepOwner)
            owner.deselect();
    }

    // `selection_` is null or { owner, text, quoteText, messageText } from the
    // message delegate's textSelection(): the text selected in this message.
    function show(eventId_, threadId_, eventType_, isSender_, isEncrypted_, isEditable_, isStateEvent_, link_, text_, showAt_, actionMessageModel_, actionRoomModel_, transactionId_, anchorScenePos_, selection_) {
        // Re-opened while still open: give the previous selection back first.
        const newOwner = (selection_ && selection_.text && selection_.owner) ? selection_.owner : null;
        releaseSelection(newOwner);
        eventId = eventId_;
        transactionId = transactionId_ || "";
        threadId = threadId_;
        eventType = eventType_;
        isEncrypted = isEncrypted_;
        isEditable = isEditable_;
        isSender = isSender_;
        isStateEvent = isStateEvent_;
        popupAnchorItem = showAt_ || null;
        actionMessageModel = actionMessageModel_ || null;
        actionRoomModel = actionRoomModel_ || null;
        if (selection_ && selection_.text) {
            text = selection_.messageText || "";
            selectedText = selection_.text;
            quoteText = selection_.quoteText || "";
            if (newOwner)
                holdSelection(newOwner);
        } else {
            text = text_ || "";
            selectedText = "";
            quoteText = "";
        }
        if (link_)
            link = link_;
        else
            link = "";

        messageActionsFilter.updateTarget();

        if (showAt_) {
            popup(showAt_);
        } else if (anchorScenePos_) {
            // Open at the press point captured by the caller's TapHandler,
            // converted into the menu parent's local coords.
            // `mapFromItem(null, ...)` is the QML idiom for scene→local.
            popupAnchorItem = null;
            const local = parent.mapFromItem(null,
                                             anchorScenePos_.x,
                                             anchorScenePos_.y);
            popup(local.x, local.y);
        } else {
            popupAnchorItem = null;
            popup();
        }
    }

    Component {
        id: reportDialog

        ReportMessage {
        }
    }

    Component.onCompleted: {
        // Use `Popup.Item` (in-window) so the (x, y) passed to `popup()` is
        // honored. On Wayland both `Popup.Native` (xdg_positioner anchored
        // to the parent surface's bounds) and `Popup.Window` (top-level
        // popup window) drop our explicit coords on the floor and either
        // land the menu at the parent's top-left or slide it to a screen
        // edge. The in-window item popup positions in QML's scene directly,
        // so the click point we hand it actually lands.
        if (messageContextMenuRoot.popupType != undefined)
            messageContextMenuRoot.popupType = 0;
        MenuSizing.applyAutoWidth(messageContextMenuRoot);
    }
    onClosed: {
        lastClosedAtMs = Date.now();
        lastClosedEventId = eventId;
        lastClosedAnchorItem = popupAnchorItem;
        popupAnchorItem = null;
        actionMessageModel = null;
        actionRoomModel = null;
        releaseSelection(null);
    }

    MessageActionSupport {
        id: messageActionSupport
    }

    KomaiMenuVisibilityFilter on contentData {
        id: messageActionsFilter

        // --- Compose section ---
        Component {
            MenuItem {
                text: qsTr("Reply with &quote")
                icon.source: "qrc:/icons/icons/ui/text-quote.svg"
                visible: messageContextMenuRoot.hasSelection
                    && messageActionSupport.canQuoteReply(messageContextMenuRoot.effectiveMessageModel,
                                                          messageContextMenuRoot.effectiveRoomModel,
                                                          messageContextMenuRoot.quoteText)

                onTriggered: {
                    // The quote now lives in the composer; the highlighted
                    // fragment has served its purpose.
                    const owner = messageContextMenuRoot.selectionOwner;
                    messageActionSupport.applyQuoteReply(messageContextMenuRoot.effectiveRoomModel,
                                                         messageContextMenuRoot.effectiveMessageModel,
                                                         messageContextMenuRoot.chatRoot,
                                                         messageContextMenuRoot.quoteText);
                    if (owner)
                        owner.deselect();
                }
            }
        }
        Component {
            MenuItem {
                text: qsTr("Repl&y")
                icon.source: "qrc:/icons/icons/ui/reply.svg"
                visible: messageActionSupport.canReply(messageContextMenuRoot.effectiveMessageModel,
                                                       messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageActionSupport.applyReply(messageContextMenuRoot.effectiveRoomModel,
                                                             messageContextMenuRoot.effectiveMessageModel,
                                                             messageContextMenuRoot.chatRoot)
            }
        }
        Component {
            MenuItem {
                text: qsTr("Reply in &Thread")
                icon.source: "qrc:/icons/icons/ui/thread.svg"
                visible: messageActionSupport.canThread(messageContextMenuRoot.effectiveMessageModel,
                                                        messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageActionSupport.applyThread(messageContextMenuRoot.effectiveRoomModel,
                                                              messageContextMenuRoot.effectiveMessageModel,
                                                              messageContextMenuRoot.chatRoot)
            }
        }
        Component {
            MenuItem {
                text: qsTr("&Edit")
                icon.source: "qrc:/icons/icons/ui/edit.svg"
                visible: messageActionSupport.canEdit(messageContextMenuRoot.effectiveMessageModel,
                                                      messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageActionSupport.applyEdit(messageContextMenuRoot.effectiveRoomModel,
                                                            messageContextMenuRoot.effectiveMessageModel,
                                                            messageContextMenuRoot.chatRoot)
            }
        }
        Component {
            MenuItem {
                text: qsTr("Re&act")
                icon.source: "qrc:/icons/icons/ui/smile-add.svg"
                visible: messageActionSupport.canReact(messageContextMenuRoot.effectiveMessageModel,
                                                       messageContextMenuRoot.effectiveRoomModel)

                // Capture targets into locals: triggering the MenuItem closes
                // the Menu and `onClosed` nulls out actionRoomModel, so the
                // async emoji-pick callback must not read effectiveRoomModel.
                // `actionMessageModel` is the message wrapper delegate Item in
                // the default flow — pass it as the emoji popup anchor so the
                // picker opens near the clicked message rather than the origin.
                onTriggered: {
                    if (emojiPopup.visible) {
                        emojiPopup.close();
                        return;
                    }
                    const targetRoom = messageContextMenuRoot.effectiveRoomModel;
                    const targetEventId = messageContextMenuRoot.eventId;
                    const candidateAnchor = messageContextMenuRoot.actionMessageModel;
                    const anchor = (candidateAnchor
                        && typeof candidateAnchor.mapToGlobal === "function")
                        ? candidateAnchor
                        : null;
                    if (!targetRoom)
                        return;
                    emojiPopup.show(anchor, targetRoom.roomId, function (plaintext, markdown) {
                        if (targetRoom && targetRoom.input)
                            targetRoom.input.reaction(targetEventId, plaintext);
                        TimelineManager.focusMessageInput();
                    });
                }
            }
        }
        Component {
            MenuItem {
                text: qsTr("&Forward")
                icon.source: "qrc:/icons/icons/ui/forward.svg"
                visible: messageActionSupport.canForward(messageContextMenuRoot.effectiveMessageModel)

                onTriggered: messageActionSupport.applyForward(messageContextMenuRoot.chatRoot,
                                                               messageContextMenuRoot.effectiveRoomModel,
                                                               messageContextMenuRoot.effectiveMessageModel)
            }
        }

        // --- Separator: Compose / Clipboard ---
        Component {
            MenuSeparator {
                visible: messageActionSupport.canReply(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canEdit(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canThread(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canReact(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canForward(messageContextMenuRoot.effectiveMessageModel)
            }
        }

        // --- Clipboard section ---
        // With a selection the first copy item copies just the fragment and
        // says so; "Copy message" then still copies the whole text.
        Component {
            MenuItem {
                text: messageContextMenuRoot.hasSelection ? qsTr("&Copy selection") : qsTr("&Copy")
                icon.source: "qrc:/icons/icons/ui/copy.svg"
                visible: messageContextMenuRoot.hasSelection || messageContextMenuRoot.text

                onTriggered: Clipboard.text = messageContextMenuRoot.hasSelection
                    ? messageContextMenuRoot.selectedText
                    : messageContextMenuRoot.text
            }
        }
        Component {
            MenuItem {
                text: qsTr("Copy messa&ge")
                icon.source: "qrc:/icons/icons/ui/copy.svg"
                visible: messageContextMenuRoot.hasSelection && messageContextMenuRoot.text

                onTriggered: Clipboard.text = messageContextMenuRoot.text
            }
        }
        // Copies the HTML of the whole message, which next to "Copy selection"
        // would read as the formatted fragment; hidden while there is one.
        Component {
            MenuItem {
                text: qsTr("Copy formatted text")
                icon.source: "qrc:/icons/icons/ui/copy.svg"
                visible: messageContextMenuRoot.hasFormattedBody && !messageContextMenuRoot.hasSelection

                onTriggered: Clipboard.text = messageContextMenuRoot.effectiveRoomModel.dataById(messageContextMenuRoot.eventId, Room.FormattedBody, "")
            }
        }
        Component {
            MenuItem {
                text: qsTr("Copy &link location")
                icon.source: "qrc:/icons/icons/ui/link.svg"
                visible: messageContextMenuRoot.link

                onTriggered: Clipboard.text = messageContextMenuRoot.link
            }
        }
        Component {
            MenuItem {
                text: qsTr("Copy link to eve&nt")
                icon.source: "qrc:/icons/icons/ui/link.svg"
                visible: messageActionSupport.canCopyEventLink(messageContextMenuRoot.effectiveMessageModel,
                                                               messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageContextMenuRoot.effectiveRoomModel.copyLinkToEvent(messageContextMenuRoot.eventId)
            }
        }

        // --- Separator: Clipboard / Manage ---
        Component {
            MenuSeparator {
                visible: messageContextMenuRoot.text
                    || messageContextMenuRoot.hasSelection
                    || messageContextMenuRoot.hasFormattedBody
                    || messageContextMenuRoot.link
                    || messageActionSupport.canCopyEventLink(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
            }
        }

        // --- Manage section ---
        Component {
            MenuItem {
                readonly property bool isPinned: messageContextMenuRoot.effectiveRoomModel
                    && messageContextMenuRoot.effectiveRoomModel.pinnedMessages
                    && messageContextMenuRoot.effectiveRoomModel.pinnedMessages.includes(messageContextMenuRoot.eventId)

                text: isPinned ? qsTr("Un&pin") : qsTr("&Pin")
                icon.source: isPinned ? "qrc:/icons/icons/ui/pin-off.svg" : "qrc:/icons/icons/ui/pin.svg"
                visible: messageActionSupport.canPin(messageContextMenuRoot.effectiveMessageModel,
                                                     messageContextMenuRoot.effectiveRoomModel)

                onTriggered: {
                    if (isPinned)
                        messageContextMenuRoot.effectiveRoomModel.unpin(messageContextMenuRoot.eventId);
                    else
                        messageContextMenuRoot.effectiveRoomModel.pin(messageContextMenuRoot.eventId);
                }
            }
        }
        Component {
            MenuItem {
                text: qsTr("Go to &message")
                icon.source: "qrc:/icons/icons/ui/go-to.svg"
                visible: messageActionSupport.canGoToMessage(messageContextMenuRoot.effectiveMessageModel,
                                                             filteredTimelineModel)

                onTriggered: function () {
                    if (!messageContextMenuRoot.eventId)
                        return;

                    chatRoot.clearSearch();
                    messageContextMenuRoot.effectiveRoomModel.showEvent(messageContextMenuRoot.eventId);
                }
            }
        }

        // --- Separator: Manage / Media ---
        Component {
            MenuSeparator {
                visible: messageActionSupport.canPin(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canGoToMessage(messageContextMenuRoot.effectiveMessageModel, filteredTimelineModel)
            }
        }

        // --- Media section ---
        Component {
            MenuItem {
                text: qsTr("&Save as")
                icon.source: "qrc:/icons/icons/ui/download.svg"
                visible: messageActionSupport.canSaveMedia(messageContextMenuRoot.effectiveMessageModel,
                                                           messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageContextMenuRoot.effectiveRoomModel.saveMedia(messageContextMenuRoot.eventId)
            }
        }
        Component {
            MenuItem {
                text: qsTr("&Open in external program")
                icon.source: "qrc:/icons/icons/ui/open-externally.svg"
                visible: messageActionSupport.canOpenMedia(messageContextMenuRoot.effectiveMessageModel,
                                                           messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageContextMenuRoot.effectiveRoomModel.openMedia(messageContextMenuRoot.eventId)
            }
        }

        // --- Separator: Media / Inspect ---
        Component {
            MenuSeparator {
                visible: messageActionSupport.canSaveMedia(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canOpenMedia(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
            }
        }

        // --- Inspect section ---
        Component {
            MenuItem {
                text: qsTr("&Read receipts")
                icon.source: "qrc:/icons/icons/ui/eye-show.svg"
                visible: messageActionSupport.canReadReceipts(messageContextMenuRoot.effectiveMessageModel,
                                                              messageContextMenuRoot.effectiveRoomModel)

                onTriggered: messageContextMenuRoot.effectiveRoomModel.showReadReceipts(messageContextMenuRoot.eventId)
            }
        }
        Component {
            MenuItem {
                text: qsTr("View raw message")
                icon.source: "qrc:/icons/icons/ui/raw-message.svg"
                visible: messageActionSupport.canViewRaw(messageContextMenuRoot.effectiveMessageModel)

                onTriggered: messageContextMenuRoot.effectiveRoomModel.viewRawMessage(messageContextMenuRoot.eventId)
            }
        }

        // --- Separator: Inspect / Moderate ---
        Component {
            MenuSeparator {
                visible: messageActionSupport.canReadReceipts(messageContextMenuRoot.effectiveMessageModel, messageContextMenuRoot.effectiveRoomModel)
                    || messageActionSupport.canViewRaw(messageContextMenuRoot.effectiveMessageModel)
            }
        }

        // --- Moderate section ---
        Component {
            MenuItem {
                text: qsTr("Report message")
                icon.source: "qrc:/icons/icons/ui/alert.svg"
                visible: messageActionSupport.canReport(messageContextMenuRoot.effectiveMessageModel, chatRoot)

                onTriggered: function () {
                    chatRoot.showDialogFromComponent(reportDialog, {
                            "eventId": messageContextMenuRoot.eventId,
                            "room": messageContextMenuRoot.effectiveRoomModel
                        });
                }
            }
        }
        Component {
            MenuItem {
                text: messageContextMenuRoot.isLocalEcho
                    ? qsTr("&Cancel send")
                    : qsTr("&Delete message")
                icon.source: "qrc:/icons/icons/ui/delete.svg"
                visible: messageActionSupport.canRemove(messageContextMenuRoot.effectiveMessageModel,
                                                        messageContextMenuRoot.effectiveRoomModel)

                onTriggered: chatRoot.openRemoveMessageDialog(messageContextMenuRoot.eventId,
                                                              messageContextMenuRoot.transactionId)
            }
        }
    }
}
