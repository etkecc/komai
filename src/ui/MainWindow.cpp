// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/MainWindow.h"
#include "avatars/default/DefaultAvatarProvider.h"
#include "chat/ChatPage.h"
#include "dock/Dock.h"
#include "encryption/DeviceVerificationFlow.h"
#include "logging/Logging.h"
#include "matrix/backend/MatrixBackendRuntimeService.h"
#include "profile/ProfileId.h"
#include "profile/ProfileManager.h"
#include "providers/BlurhashProvider.h"
#include "providers/ColorImageProvider.h"
#include "providers/MxcImageProvider.h"
#include "settings/core/SettingsDefinitions.h"
#include "settings/ui/facade/UserSettingsPage.h"
#include "timeline/RoomlistModel.h"
#include "timeline/TimelineViewManager.h"
#include "ui/NotificationAction.h"
#include "ui/Theme.h"
#include "ui/TrayIcon.h"
#include "utils/QtWorkerTask.h"
#include "utils/Utils.h"
#include "voip/CallManager.h"
#include "voip/WebRTCSession.h"
#include <QApplication>
#include <QDesktopServices>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMessageBox>
#include <QQuickItem>

#ifdef KOMAI_DBUS_SYS
#include "dbus/Api.h"
#endif

MainWindow *MainWindow::instance_ = nullptr;

namespace {
constexpr int kWindowMinHeightPx = 420;
constexpr int kWindowMinWidthPx  = 340;

struct StartRestoredBackendResult
{
    std::optional<komai::MatrixBackendHandleInfo> handleInfo;
    QString error;
};

void
hideMenuOnWaylandMousePress()
{
#if defined(Q_OS_LINUX)
    if (QGuiApplication::platformName() == "wayland")
        emit MainWindow::instance()->hideMenu();
#endif
}
}

QObject *
MainWindow::pageStack()
{
    auto *root = rootObject();
    if (!root)
        return nullptr;
    return root->findChild<QObject *>(QStringLiteral("mainWindow"));
}

bool
MainWindow::handleNavigationMouseButtonEvent(QEvent *event)
{
    if (!event)
        return false;

    if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease)
        return false;

    auto *mouseEvent = static_cast<QMouseEvent *>(event);
    if (!mouseEvent)
        return false;

    const bool isPress   = event->type() == QEvent::MouseButtonPress;
    const bool isRelease = event->type() == QEvent::MouseButtonRelease;

    if (mouseEvent->button() == Qt::BackButton) {
        if (isPress)
            hideMenuOnWaylandMousePress();
        komai::logging::ui()->info("[nav-history] mouse BackButton {}",
                                   isPress ? "pressed" : "released");
        if (isPress) {
            backButtonPressSeen_ = true;
            // If a page is pushed on the stack (Login, Register, Settings),
            // pop it instead of navigating room history.
            auto *stack = pageStack();
            if (stack && stack->property("depth").toInt() > 1) {
                komai::logging::ui()->info(
                  "[nav-history] BackButton: popping page stack (depth={})",
                  stack->property("depth").toInt());
                QMetaObject::invokeMethod(stack, "popPage");
            } else if (auto *mgr = ChatPage::instance()->timelineManager()) {
                mgr->navigateBack();
            }
        } else if (isRelease) {
            if (!backButtonPressSeen_) {
                // Press may have been consumed by QML; check stack depth here too.
                auto *stack = pageStack();
                if (stack && stack->property("depth").toInt() > 1) {
                    komai::logging::ui()->info(
                      "[nav-history] BackButton release: popping page stack (depth={})",
                      stack->property("depth").toInt());
                    QMetaObject::invokeMethod(stack, "popPage");
                } else if (auto *mgr = ChatPage::instance()->timelineManager()) {
                    mgr->navigateBack();
                }
            }
            backButtonPressSeen_ = false;
        }
        event->accept();
        return true;
    }

    if (mouseEvent->button() == Qt::ForwardButton) {
        if (isPress)
            hideMenuOnWaylandMousePress();
        komai::logging::ui()->info("[nav-history] mouse ForwardButton {}",
                                   isPress ? "pressed" : "released");
        if (isPress) {
            forwardButtonPressSeen_ = true;
            // Don't navigate room history while a page is pushed on the stack.
            auto *stack = pageStack();
            if (!stack || stack->property("depth").toInt() <= 1) {
                if (auto *mgr = ChatPage::instance()->timelineManager())
                    mgr->navigateForward();
            }
        } else if (isRelease) {
            if (!forwardButtonPressSeen_) {
                // Press may have been consumed by QML; check stack depth here too.
                auto *stack = pageStack();
                if (stack && stack->property("depth").toInt() > 1) {
                    // Suppress — don't navigate room history while on a pushed page.
                } else if (auto *mgr = ChatPage::instance()->timelineManager()) {
                    mgr->navigateForward();
                }
            }
            forwardButtonPressSeen_ = false;
        }
        event->accept();
        return true;
    }

    return false;
}

bool
MainWindow::event(QEvent *event)
{
    if (handleNavigationMouseButtonEvent(event))
        return true;

    return QQuickView::event(event);
}

MainWindow::MainWindow(QWindow *parent, bool showProfileSwitcherOnStartup)
  : QQuickView(parent)
  , userSettings_{UserSettings::instance()}
  , showProfileSwitcherOnStartup_{showProfileSwitcherOnStartup}
{
    instance_        = this;
    startupHeadline_ = tr("Starting Komai");
    startupDetail_   = tr("Checking your profile...");

    MainWindow::setWindowTitle(0);
    setObjectName(QStringLiteral("MainWindow"));
    setResizeMode(QQuickView::SizeRootObjectToView);
    setMinimumHeight(kWindowMinHeightPx);
    setMinimumWidth(kWindowMinWidthPx);
    restoreWindowSize();

    chat_page_ = new ChatPage(userSettings_, this);
    registerQmlTypes();

    setColor(Theme::paletteFromTheme(userSettings_->uiThemeSlug()).window().color());
    setSource(QUrl(QStringLiteral("qrc:///resources/qml/shell/Root.qml")));

    trayIcon_ = new TrayIcon(
      QStringLiteral(":/logos/komai.svg"), QStringLiteral(":/logos/komai-monochrome.svg"), this);
    userSettings_->setNotificationsAccountRuntimeHooks(
      []() -> std::uint64_t {
          const auto *window = MainWindow::instance();
          return window ? window->matrixBackendHandleId() : 0;
      },
      [](std::uint64_t handleId, QString *errorOut) -> std::optional<bool> {
          return komai::MatrixBackendRuntimeService::fetchAccountNotificationsEnabled(
            komai::matrix_backend::blockingCallContext(), handleId, errorOut);
      },
      [](std::uint64_t handleId, bool enabled, QString *errorOut) -> bool {
          return komai::MatrixBackendRuntimeService::setAccountNotificationsEnabled(
            komai::matrix_backend::blockingCallContext(), handleId, enabled, errorOut);
      });

    connect(chat_page_, &ChatPage::closing, this, [this] { transitionToLoginPage(QString()); });
    connect(chat_page_, &ChatPage::attentionCountChanged, this, &MainWindow::setAttentionCount);
    connect(chat_page_, &ChatPage::showLoginPage, this, [this](const QString &msg) {
        transitionToLoginPage(msg);
    });
    connect(chat_page_, &ChatPage::showNotification, this, &MainWindow::showNotification);
    connect(chat_page_,
            &ChatPage::showNotificationWithActions,
            this,
            &MainWindow::showNotificationWithActions);

    connect(
      userSettings_.get(), &UserSettings::uiThemeSlugChanged, this, [this](const QString &theme) {
          setColor(Theme::paletteFromTheme(theme).window().color());
      });
    connect(userSettings_.get(),
            &UserSettings::desktopSystemTrayEnabledChanged,
            trayIcon_,
            &TrayIcon::setVisible);
    connect(userSettings_.get(),
            &UserSettings::desktopAttentionWindowTitleEnabledChanged,
            this,
            [this](bool) { updateAttentionIndicators(); });
    connect(userSettings_.get(),
            &UserSettings::desktopAttentionAppBadgeEnabledChanged,
            this,
            [this](bool) { updateAttentionIndicators(); });
    connect(trayIcon_,
            SIGNAL(activated(QSystemTrayIcon::ActivationReason)),
            this,
            SLOT(iconActivated(QSystemTrayIcon::ActivationReason)));

#ifdef KOMAI_DBUS_SYS
    connect(userSettings_.get(),
            &UserSettings::integrationsDbusApiAccessChanged,
            this,
            [this](int) { refreshDbusAvailability(); });
#endif

    trayIcon_->setVisible(userSettings_->desktopSystemTrayEnabled());
    dock_ = new Dock(this);
    updateAttentionIndicators();

    // load cache on event loop
    QTimer::singleShot(0, this, [this] {
        if (showProfileSwitcherOnStartup_) {
            setStartupStatus(tr("Starting Komai"), tr("Opening the profile chooser..."));
            komai::logging::ui()->info(
              "Startup selector mode active, showing profile switcher page");
            emit showProfileSwitcherPageRequested();
            return;
        }

        const auto snapshot = userSettings_->sessionSnapshot();
        komai::logging::ui()->info(
          "Startup loaded session status (has_user_id={}, has_access_token={}, "
          "has_device_id={}, has_homeserver={}, user_id='{}', device_id='{}', "
          "homeserver='{}')",
          !snapshot.userId.trimmed().isEmpty(),
          !snapshot.accessToken.trimmed().isEmpty(),
          !snapshot.deviceId.trimmed().isEmpty(),
          !snapshot.homeserver.trimmed().isEmpty(),
          snapshot.userId.toStdString(),
          snapshot.deviceId.toStdString(),
          snapshot.homeserver.toStdString());

        if (hasActiveUser()) {
            setStartupStatus(tr("Starting Komai"), tr("Restoring your session..."));
            komai::logging::ui()->info("User already signed in, showing chat page");
            showChatPage(userSettings_->hasPersistedSessionIdentity());
            return;
        }

        // Also catches media an older version left behind at logout. Only
        // without a session identity: a locked keyring also leaves no active
        // session, but the user is still signed in.
        if (!userSettings_->hasPersistedSessionIdentity())
            profile_manager::removeSessionCaches(userSettings_->profile());
        setStartupStatus(tr("Welcome to Komai"), tr("Preparing sign-in..."));
        emit switchToWelcomePage();
    });
}

void
MainWindow::setAttentionCount(int attentionCount)
{
    attentionCount_ = attentionCount;
    updateAttentionIndicators();
}

void
MainWindow::updateAttentionIndicators()
{
    const int titleAttentionCount =
      userSettings_->desktopAttentionWindowTitleEnabled() ? attentionCount_ : 0;
    const int appBadgeAttentionCount =
      userSettings_->desktopAttentionAppBadgeEnabled() ? attentionCount_ : 0;

    setWindowTitle(titleAttentionCount);
    trayIcon_->setAttentionCount(attentionCount_);
    dock_->setAttentionCount(appBadgeAttentionCount);
}

void
MainWindow::registerQmlTypes()
{
    imgProvider = new MxcImageProvider();
    engine()->addImageProvider(QStringLiteral("MxcImage"), imgProvider);
    engine()->addImageProvider(QStringLiteral("colorimage"), new ColorImageProvider());
    engine()->addImageProvider(QStringLiteral("blurhash"), new BlurhashProvider());
    engine()->addImageProvider(QStringLiteral("default-avatar"), new DefaultAvatarProvider());

    QObject::connect(engine(), &QQmlEngine::quit, &QGuiApplication::quit);

#ifdef KOMAI_DBUS_SYS
    refreshDbusAvailability();
#endif
}

#ifdef KOMAI_DBUS_SYS
void
MainWindow::refreshDbusAvailability()
{
    RoomlistModel *chatRoomModel = nullptr;
    if (chat_page_ && chat_page_->timelineManager())
        chatRoomModel = chat_page_->timelineManager()->rooms();

    constexpr int integrationsDbusAccessDisabled = 0;
    const auto shouldExpose =
      UserSettings::instance()->integrationsDbusApiAccess() != integrationsDbusAccessDisabled;

    const auto service = komai::dbus::serviceName(userSettings_->profile());

    if (!shouldExpose) {
        if (chatRoomModel)
            chatRoomModel->setDbusInterfaceEnabled(false);

        QDBusConnection::sessionBus().unregisterObject(QStringLiteral("/"));
        if (dbusAvailable_ && !QDBusConnection::sessionBus().unregisterService(service))
            komai::logging::ui()->warn("Could not unregister D-Bus service");
        dbusAvailable_ = false;
        return;
    }

    if (!QDBusConnection::sessionBus().isConnected()) {
        komai::logging::ui()->warn("Could not connect to D-Bus");
        dbusAvailable_ = false;
        return;
    }

    if (!dbusAvailable_) {
        if (QDBusConnection::sessionBus().registerService(service)) {
            komai::dbus::init();
            komai::logging::ui()->info("Initialized D-Bus as {}", service.toStdString());
            dbusAvailable_ = true;
        } else {
            komai::logging::ui()->warn("Could not register D-Bus service: {}",
                                       service.toStdString());
            return;
        }
    }

    if (chatRoomModel)
        chatRoomModel->setDbusInterfaceEnabled(true);
}
#endif

void
MainWindow::runNotificationAction(int kind, const QUrl &target)
{
    if (target.isEmpty())
        return;

    switch (kind) {
    case komai::NotificationAction::RevealInFolder: {
        const QString localPath = target.isLocalFile() ? target.toLocalFile() : target.toString();
        if (!utils::revealInFileManager(localPath)) {
            komai::logging::ui()->warn("Failed to reveal file '{}' in file manager",
                                       localPath.toStdString());
        }
        return;
    }
    case komai::NotificationAction::OpenUrl:
    default:
        if (!QDesktopServices::openUrl(target)) {
            komai::logging::ui()->warn("Failed to open notification action target '{}'",
                                       target.toString().toStdString());
        }
        return;
    }
}

void
MainWindow::setWindowTitle(int attentionCount)
{
    QString name = QStringLiteral("Komai");

    if (!userSettings_.data()->profile().isEmpty())
        name += " | " + userSettings_.data()->profile();
    if (attentionCount > 0) {
        name.append(QString{QStringLiteral(" (%1)")}.arg(attentionCount));
    }
    QQuickView::setTitle(name);
}

// HACK: https://bugreports.qt.io/browse/QTBUG-83972, qtwayland cannot auto hide menu
void
MainWindow::mousePressEvent(QMouseEvent *event)
{
    hideMenuOnWaylandMousePress();

    return QQuickView::mousePressEvent(event);
}

void
MainWindow::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Alt || event->key() == Qt::Key_AltGr)
        updateAltPressedState(true);
    else if (event->modifiers() & Qt::AltModifier)
        updateAltPressedState(true);
    QQuickView::keyPressEvent(event);
}

void
MainWindow::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Alt || event->key() == Qt::Key_AltGr)
        updateAltPressedState(false);
    else
        updateAltPressedState((event->modifiers() & Qt::AltModifier) != 0);
    QQuickView::keyReleaseEvent(event);
}

void
MainWindow::focusOutEvent(QFocusEvent *event)
{
    updateAltPressedState(false);
    QQuickView::focusOutEvent(event);
}

void
MainWindow::updateAltPressedState(bool altPressed)
{
    if (altPressed_ == altPressed)
        return;

    altPressed_ = altPressed;
    emit altPressedChanged();
}

void
MainWindow::restoreWindowSize()
{
    int savedWidth  = userSettings_->windowWidth();
    int savedHeight = userSettings_->windowHeight();

    komai::logging::ui()->info("Restoring window size {}x{}", savedWidth, savedHeight);

    if (savedWidth <= 0 || savedHeight <= 0) {
        komai::logging::ui()->warn("Loaded invalid window size, falling back to defaults {}x{}",
                                   settings::core::definitions::kDefaultWindowWidthPx,
                                   settings::core::definitions::kDefaultWindowHeightPx);
        resize(settings::core::definitions::kDefaultWindowWidthPx,
               settings::core::definitions::kDefaultWindowHeightPx);
    } else {
        resize(savedWidth, savedHeight);
    }
}

void
MainWindow::saveCurrentWindowSize()
{
    QSize current = size();
    userSettings_->setWindowWidth(current.width());
    userSettings_->setWindowHeight(current.height());
}

void
MainWindow::showChatPage(bool hadSessionIdentity)
{
    if (!userSettings_->hasActiveSession()) {
        const auto snapshot = userSettings_->sessionSnapshot();
        komai::logging::ui()->warn(
          "Refusing to show chat page without a persisted active session "
          "(has_user_id={}, has_access_token={}, has_device_id={}, has_homeserver={})",
          !snapshot.userId.trimmed().isEmpty(),
          !snapshot.accessToken.trimmed().isEmpty(),
          !snapshot.deviceId.trimmed().isEmpty(),
          !snapshot.homeserver.trimmed().isEmpty());
        setStartupStatus(tr("Welcome to Komai"), tr("Preparing sign-in..."));
        transitionToLoginPage(QString());
        return;
    }

    setStartupStatus(tr("Starting Komai"), tr("Restoring your session..."));
    emit switchToStartupRestorePage();
    startMatrixBackendHandleForActiveSession(hadSessionIdentity);
}

void
MainWindow::continueShowChatPageAfterBackendStart(bool hadSessionIdentity)
{
    const auto snapshot = userSettings_->sessionSnapshot();
    komai::logging::ui()->info(
      "Keeping startup-restore page visible; deferring chat bootstrap to the "
      "next event turn");

    QTimer::singleShot(0, this, [this, snapshot, hadSessionIdentity] {
        if (matrixBackendHandleId_ == 0 || !chat_page_) {
            komai::logging::ui()->warn(
              "Skipping deferred chat bootstrap because the matrix-sdk backend "
              "handle is no longer active");
            return;
        }

        komai::logging::ui()->info("Running deferred chat bootstrap for user '{}'",
                                   snapshot.userId.toStdString());
        chat_page_->bootstrap(snapshot.userId,
                              snapshot.deviceId,
                              snapshot.homeserver,
                              snapshot.accessToken,
                              hadSessionIdentity);
        komai::logging::ui()->info("Finished deferred chat bootstrap");
        if (!chat_page_ || matrixBackendHandleId_ == 0) {
            komai::logging::ui()->warn(
              "Skipping chat-page switch after deferred bootstrap because the "
              "matrix-sdk backend handle is no longer active");
            return;
        }

        emit switchToChatPage();
        komai::logging::ui()->info("Switched to chat page after deferred bootstrap");

        auto *timelineManager = chat_page_->timelineManager();
        auto *rooms           = timelineManager ? timelineManager->rooms() : nullptr;
        if (rooms) {
            komai::logging::ui()->info(
              "Deferring saved-room restore until after the first chat frame");
            connect(
              this,
              &QQuickWindow::frameSwapped,
              rooms,
              [rooms]() {
                  komai::logging::ui()->info(
                    "Queueing saved-room restore on the event loop after the first chat "
                    "frame");
                  QTimer::singleShot(
                    0, rooms, [rooms]() { rooms->resumeDeferredStartupCurrentRoomRestore(); });
              },
              Qt::SingleShotConnection);
        }
    });
}

void
MainWindow::showStartupRestorePage()
{
    setStartupStatus(tr("Starting Komai"), tr("Restoring your session..."));
    emit switchToStartupRestorePage();
}

void
MainWindow::startMatrixBackendHandleForActiveSession(bool hadSessionIdentity)
{
    if (!userSettings_->hasActiveSession())
        return;

    stopMatrixBackendHandle();
    const auto requestId           = ++matrixBackendStartupRequestId_;
    const auto normalizedProfileId = profile_id::normalized(userSettings_->profile());
    komai::qt_worker_task::runQueued(
      this,
      [normalizedProfileId]() {
          StartRestoredBackendResult result;
          const auto context = komai::matrix_backend::blockingCallContext();
          result.handleInfo  = komai::MatrixBackendRuntimeService::startRestoredBackend(
            context, normalizedProfileId, &result.error);
          return result;
      },
      [requestId, hadSessionIdentity, normalizedProfileId](MainWindow *window,
                                                           StartRestoredBackendResult result) {
          if (window->matrixBackendStartupRequestId_ != requestId) {
              if (result.handleInfo && result.handleInfo->handleId != 0) {
                  QString stopError;
                  if (!komai::MatrixBackendRuntimeService::stopBackend(result.handleInfo->handleId,
                                                                       &stopError)) {
                      komai::logging::ui()->warn(
                        "Failed to stop stale matrix-sdk backend handle {} after startup "
                        "request replacement: {}",
                        result.handleInfo->handleId,
                        stopError.toStdString());
                  }
              }
              return;
          }

          if (!result.handleInfo) {
              komai::logging::ui()->warn(
                "Failed to start matrix-sdk backend handle for profile '{}': {}",
                normalizedProfileId.toStdString(),
                result.error.toStdString());
              window->setStartupStatus(MainWindow::tr("Welcome to Komai"),
                                       MainWindow::tr("Preparing sign-in..."));
              window->transitionToLoginPage(
                MainWindow::tr("Failed to initialize the Matrix session. Please sign in again."));
              return;
          }

          if (result.handleInfo->restoreFailure.isSet()) {
              komai::logging::ui()->warn(
                "Local matrix-sdk store for profile '{}' is unusable ({}); keeping the startup "
                "page up instead of asking to sign in again: {}",
                normalizedProfileId.toStdString(),
                result.handleInfo->restoreFailure.kind.toStdString(),
                result.handleInfo->restoreFailure.detail.toStdString());
              window->showStartupRestoreFailure(result.handleInfo->restoreFailure);
              return;
          }

          if (!result.handleInfo->hasSession || result.handleInfo->handleId == 0) {
              komai::logging::ui()->info(
                "No persisted matrix-sdk session is available yet for profile "
                "'{}'; refusing to continue startup without a restored backend "
                "handle",
                normalizedProfileId.toStdString());
              window->setStartupStatus(MainWindow::tr("Welcome to Komai"),
                                       MainWindow::tr("Preparing sign-in..."));
              window->transitionToLoginPage(
                MainWindow::tr("Failed to initialize the Matrix session. Please sign in again."));
              return;
          }

          window->matrixBackendHandleId_ = result.handleInfo->handleId;
          window->matrixBackendAuthType_ = result.handleInfo->authType;
          komai::logging::ui()->info(
            "Started matrix-sdk backend handle {} for profile '{}' "
            "(auth_type='{}', user_id='{}', device_id='{}', homeserver='{}')",
            window->matrixBackendHandleId_,
            normalizedProfileId.toStdString(),
            result.handleInfo->authType.toStdString(),
            result.handleInfo->userId.toStdString(),
            result.handleInfo->deviceId.toStdString(),
            result.handleInfo->homeserverUrl.toStdString());

          komai::MatrixBackendRuntimeService::startMediaProxy(window->matrixBackendHandleId_);

          QString error;
          window->setStartupStatus(MainWindow::tr("Starting Komai"),
                                   MainWindow::tr("Opening your rooms..."));
          if (!komai::MatrixBackendRuntimeService::startSync(window->matrixBackendHandleId_,
                                                             &error)) {
              komai::logging::ui()->warn(
                "Failed to start matrix-sdk sync for backend handle {}: {}",
                window->matrixBackendHandleId_,
                error.toStdString());
          } else {
              komai::logging::ui()->info("Started matrix-sdk sync for backend handle {}",
                                         window->matrixBackendHandleId_);
          }

          window->continueShowChatPageAfterBackendStart(hadSessionIdentity);
      });
}

void
MainWindow::stopMatrixBackendHandle()
{
    ++matrixBackendStartupRequestId_;

    if (matrixBackendHandleId_ == 0)
        return;

    const auto handleId    = matrixBackendHandleId_;
    matrixBackendHandleId_ = 0;
    matrixBackendAuthType_.clear();

    komai::MatrixBackendRuntimeService::stopMediaProxy(handleId);

    QString error;
    if (!komai::MatrixBackendRuntimeService::stopBackend(handleId, &error)) {
        komai::logging::ui()->warn(
          "Failed to stop matrix-sdk backend handle {}: {}", handleId, error.toStdString());
        return;
    }

    komai::logging::ui()->info("Stopped matrix-sdk backend handle {}", handleId);
}

void
MainWindow::transitionToLoginPage(const QString &error)
{
    stopMatrixBackendHandle();
    emit switchToLoginPage(error);
}

void
MainWindow::setStartupStatus(const QString &headline, const QString &detail)
{
    if (startupHeadline_ == headline && startupDetail_ == detail && !startupFailed_)
        return;

    startupHeadline_ = headline;
    startupDetail_   = detail;
    startupFailed_   = false;
    startupDataPath_.clear();
    startupTechnicalDetail_.clear();
    emit startupStatusChanged();
}

void
MainWindow::showStartupRestoreFailure(const komai::MatrixRestoreFailure &failure)
{
    // One sentence per line: centered text wraps poorly, and short lines fit
    // the page without leaving a lone word behind.
    const QString keepsData =
      tr("Nothing has been deleted: your session and messages are still on this device.");

    if (failure.kind == QStringLiteral("store_key_unavailable")) {
        startupHeadline_ = tr("Can't unlock this profile's data");
        startupDetail_ =
          tr("Komai couldn't read the key that protects this profile's local data.") +
          QStringLiteral("\n") +
          tr("Unlock your system keyring or password manager, then try again.");
    } else {
        startupHeadline_ = tr("Can't read this profile's data");
        startupDetail_   = tr("Komai couldn't read this profile's local data.") +
                         QStringLiteral("\n") +
                         tr("This can happen after using a newer version of Komai with the "
                            "same profile.") +
                         QStringLiteral("\n") + tr("Update Komai, then try again.");
    }
    startupDetail_ += QStringLiteral("\n\n") + keepsData;

    startupFailed_          = true;
    startupDataPath_        = failure.matrixDataRoot;
    startupTechnicalDetail_ = failure.detail;
    emit startupStatusChanged();
    emit switchToStartupRestorePage();
}

void
MainWindow::retryStartup()
{
    showChatPage(userSettings_->hasPersistedSessionIdentity());
}

void
MainWindow::openStartupDataFolder()
{
    if (!startupDataPath_.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(startupDataPath_));
}

void
MainWindow::showUserSettingsPage()
{
    emit showUserSettingsPageRequested();
}

void
MainWindow::showUserSettingsPage(int initialTab)
{
    emit showUserSettingsPageWithTabRequested(initialTab);
}

void
MainWindow::showUserSettingsPage(int initialTab, const QString &scrollToSection)
{
    emit showUserSettingsPageWithTabAndSectionRequested(initialTab, scrollToSection);
}

bool
KomaiFixupPaletteEventFilter::eventFilter(QObject *obj, QEvent *event)
{
    // Workaround for the QGuiApplication palette not being applied to toplevel windows for some
    // reason?!?
    if (event->type() == QEvent::ChildAdded &&
        obj->metaObject()->className() == QStringLiteral("QQuickRootItem")) {
        auto windows = QGuiApplication::topLevelWindows();
        for (const auto window : std::as_const(windows)) {
            if (window->property("posted").isValid())
                continue;
            QGuiApplication::postEvent(window, new QEvent(QEvent::ApplicationPaletteChange));
            window->setProperty("posted", true);
        }
    }
    return false;
}

void
MainWindow::closeEvent(QCloseEvent *event)
{
    if (WebRTCSession::instance().state() != webrtc::State::DISCONNECTED) {
        if (QMessageBox::question(
              nullptr, QStringLiteral("Komai"), QStringLiteral("A call is in progress. Quit?")) !=
            QMessageBox::Yes) {
            event->ignore();
            return;
        }
    }

    if (qApp->isSavingSession() || !isVisible() || !pageSupportsTray())
        return;

    if (userSettings_->desktopSystemTrayEnabled()) {
        event->ignore();
        hide();
        return;
    }

    if (!userSettings_->desktopSystemTrayFirstClosePrompted() &&
        QSystemTrayIcon::isSystemTrayAvailable()) {
        event->ignore();
        emit openCloseToTrayPromptDialog();
        return;
    }
}

void
MainWindow::iconActivated(QSystemTrayIcon::ActivationReason reason)
{
    switch (reason) {
    case QSystemTrayIcon::Trigger:
        if (!isVisible()) {
            show();
        } else {
            hide();
        }
        break;
    default:
        break;
    }
}

bool
MainWindow::hasActiveUser()
{
    return userSettings_->hasActiveSession();
}

bool
MainWindow::pageSupportsTray() const
{
    return userSettings_ && userSettings_->hasActiveSession();
}

inline void
MainWindow::showDialog(QWidget *dialog)
{
    dialog->setWindowFlags(Qt::WindowType::Dialog | Qt::WindowType::WindowCloseButtonHint |
                           Qt::WindowType::WindowTitleHint);
    dialog->raise();
    dialog->show();
    utils::centerWidget(dialog, this);
    dialog->window()->windowHandle()->setTransientParent(this);
}

void
MainWindow::addPerRoomWindow(const QString &room, QWindow *window)
{
    roomWindows_.insert(room, window);
    if (matrixBackendHandleId_ != 0 && !room.isEmpty()) {
        komai::MatrixBackendRuntimeService::subscribeToRoom(matrixBackendHandleId_, room);
    }
}
void
MainWindow::removePerRoomWindow(const QString &room, QWindow *window)
{
    roomWindows_.remove(room, window);
    if (matrixBackendHandleId_ != 0 && !room.isEmpty()) {
        komai::MatrixBackendRuntimeService::unsubscribeFromRoom(matrixBackendHandleId_, room);
    }
}
QWindow *
MainWindow::windowForRoom(const QString &room)
{
    if (ChatPage::instance()->timelineManager()->rooms()->currentRoomPreview().roomid_ == room)
        return this;
    else if (auto res = roomWindows_.find(room); res != roomWindows_.end())
        return res.value();
    return nullptr;
}

QString
MainWindow::focusedRoom() const
{
    auto focus = QGuiApplication::focusWindow();
    if (!focus)
        return {};

    if (focus == this)
        return ChatPage::instance()->timelineManager()->rooms()->currentRoomPreview().roomid_;

    auto i = roomWindows_.constBegin();
    while (i != roomWindows_.constEnd()) {
        if (i.value() == focus)
            return i.key();
        ++i;
    }

    return nullptr;
}

#include "moc_MainWindow.cpp"
