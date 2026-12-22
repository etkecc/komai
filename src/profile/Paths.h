// SPDX-FileCopyrightText: Nheko Contributors
// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>

namespace app_paths {

QString
normalizedProfileId(QStringView profileId);
QString
encodedIdComponent(QStringView value);

/// Resolves the executable path to use when re-launching Komai (the profile
/// switcher's detached relaunch and the generated `.desktop` Exec line). Honours
/// the `KOMAI_EXECUTABLE_PATH` override when it points at an executable, so
/// AppImage-wrapped packages can route relaunches through their wrapper entry
/// point (e.g. /usr/bin/komai) instead of the inner binary, which is not
/// independently executable. Falls back to the running executable.
QString
executablePathForRelaunch();

namespace config {
QString
profileConfigFile(QStringView profileId);
QString
profileStateFile(QStringView profileId);
QString
profileSessionFile(QStringView profileId);
QString
profileSecretsFile(QStringView profileId);
} // namespace config

namespace data {
QString
profileDirectory(QStringView profileId);
QString
userThemesDirectory();
QStringList
themeSearchDirectories();
} // namespace data

namespace desktop {

/// Whether this runtime can manage per-profile desktop entries for launcher/badge isolation.
bool
supportsProfileDesktopEntries();

/// Returns a valid desktop-entry ID for a profile-scoped app identity.
QString
profileDesktopEntryId(QStringView profileId);

/// Returns the user-local applications directory used for explicit profile launchers.
QString
applicationsDirectory();

/// Returns the full user-local desktop entry path for a profile.
QString
profileDesktopEntryFile(QStringView profileId);

/// Returns the first matching existing desktop entry path for a profile, or empty if none exists.
QString
findInstalledProfileDesktopEntry(QStringView profileId);

/// Creates or updates the user-local desktop entry for a profile launcher.
bool
ensureProfileDesktopEntry(QStringView profileId,
                          QStringView executablePath,
                          QString *errorOut = nullptr);

/// Removes the user-local desktop entry for a profile launcher.
bool
removeProfileDesktopEntry(QStringView profileId, QString *errorOut = nullptr);

} // namespace desktop

namespace cache {

/// Maximum age (in days since last access) before cached media files
/// are eligible for automatic removal by the hourly purge timer.
inline constexpr int mediaPurgeAgeDays = 14;

QString
root();

/// Profile-specific cache directory root.
QString
profileDirectory(QStringView profileId);

/// Root of all cached media for a profile (for stats, total purge).
QString
mediaRoot(QStringView profileId);

/// Per-room media cache directory.
QString
roomMediaDirectory(QStringView profileId, QStringView roomId);

/// Shared (cross-room) media cache directory (avatars, stickers, etc.).
QString
sharedMediaDirectory(QStringView profileId);

/// Directory of the timelineMediaFile() entries.
QString
timelineMediaDirectory(QStringView profileId);

/// Cache path for a timeline item's full file (played media, animated images),
/// named after the digest of its media source (a row's mediaSourceKey): every
/// view of the same media shares one file, and an edited item never resolves
/// to its old one. Profile-wide, no suffix (FFmpeg and the image readers detect
/// the format from the content). Empty unless sourceKey is a hex SHA-256.
QString
timelineMediaFile(QStringView profileId, QStringView sourceKey);

/// Copy of a timeline item's media handed to an external program, under its
/// original file name, which external programs go by. One folder per media
/// source, so attachments sharing a name don't overwrite each other and the
/// same media reuses its copy. Empty unless sourceKey is a hex SHA-256 and
/// fileName a plain file name.
QString
timelineMediaOpenFile(QStringView profileId, QStringView sourceKey, QStringView fileName);

/// Directory of the timelineMediaOpenFile() folders.
QString
timelineMediaOpenDirectory(QStringView profileId);

/// Cache path for a downloaded media file.
/// If roomId is non-empty the file is placed under the room's directory,
/// otherwise under the shared directory.
QString
mediaFileForMxc(QStringView profileId,
                QStringView mxcId,
                QStringView suffix,
                QStringView roomId = {});

/// Cache path for a full download when the file suffix is unknown.
QString
mediaFullFileForMxc(QStringView profileId, QStringView mxcId, QStringView roomId = {});

/// Cache path for a thumbnail.
QString
mediaThumbnailFileForMxc(QStringView profileId,
                         QStringView mxcId,
                         const QSize &requestedSize,
                         bool crop,
                         double radius,
                         QStringView roomId = {});

QString
notificationsDirectory(QStringView profileId);
QString
roomNotificationAvatarFile(QStringView profileId, QStringView roomId);

QString
httpCacheDirectory(QStringView profileId);
QString
altSvcCacheFile(QStringView profileId);
} // namespace cache

} // namespace app_paths
