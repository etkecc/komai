// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::{ffi, matrix_backend};

use super::blocking::ffi_block_on;

pub(crate) fn matrix_restore_session_preview(
    context: ffi::MatrixFfiBlockingContext,
    profile_id: &str,
) -> Result<ffi::MatrixRestorePreview, String> {
    let preview = ffi_block_on(
        context,
        "matrix_restore_session_preview",
        matrix_backend::bootstrap::restore_session_preview(profile_id),
    )?;

    Ok(ffi::MatrixRestorePreview {
        has_session: preview.has_session,
        session_source: preview.session_source,
        auth_type: preview.auth_type,
        homeserver_url: preview.homeserver_url,
        user_id: preview.user_id,
        device_id: preview.device_id,
        state_store_root: preview.state_store_root,
        cache_root: preview.cache_root,
    })
}

pub(crate) fn matrix_start_restored_backend(
    context: ffi::MatrixFfiBlockingContext,
    profile_id: &str,
) -> Result<ffi::MatrixBackendHandleInfo, String> {
    let result = ffi_block_on(
        context,
        "matrix_start_restored_backend",
        matrix_backend::runtime::start_restored_backend(profile_id),
    );

    // Store failures come back as a structured result rather than an error so
    // the UI can tell them apart from a lost session.
    let result = match result {
        Ok(result) => result,
        Err(error) => return restore_failure_handle_info(error),
    };

    Ok(ffi::MatrixBackendHandleInfo {
        handle_id: result.handle_id,
        has_session: result.has_session,
        auth_type: result.auth_type,
        homeserver_url: result.homeserver_url,
        user_id: result.user_id,
        device_id: result.device_id,
        restore_failure: no_restore_failure(),
    })
}

fn no_restore_failure() -> ffi::MatrixRestoreFailure {
    ffi::MatrixRestoreFailure {
        kind: String::new(),
        detail: String::new(),
        matrix_data_root: String::new(),
    }
}

fn restore_failure_handle_info(
    error: matrix_backend::bootstrap::RestoreError,
) -> Result<ffi::MatrixBackendHandleInfo, String> {
    use matrix_backend::bootstrap::RestoreError;

    let detail = error.to_string();
    let (kind, matrix_data_root) = match error {
        RestoreError::Other(detail) => return Err(detail),
        RestoreError::StoreUnreadable { matrix_data_root, .. } => ("store_unreadable", matrix_data_root),
        RestoreError::StoreKeyUnavailable { matrix_data_root, .. } => {
            ("store_key_unavailable", matrix_data_root)
        }
    };
    let restore_failure =
        ffi::MatrixRestoreFailure { kind: kind.to_owned(), detail, matrix_data_root };

    Ok(ffi::MatrixBackendHandleInfo {
        handle_id: 0,
        has_session: true,
        auth_type: String::new(),
        homeserver_url: String::new(),
        user_id: String::new(),
        device_id: String::new(),
        restore_failure,
    })
}

pub(crate) fn matrix_logout_backend(
    context: ffi::MatrixFfiBlockingContext,
    handle_id: u64,
) -> Result<(), String> {
    ffi_block_on(
        context,
        "matrix_logout_backend",
        matrix_backend::runtime::logout_backend(handle_id),
    )
}

pub(crate) fn matrix_stop_backend(handle_id: u64) -> Result<(), String> {
    matrix_backend::runtime::stop_backend(handle_id)
}

pub(crate) fn matrix_start_media_proxy(handle_id: u64) -> Result<u16, String> {
    matrix_backend::runtime::start_media_proxy(handle_id)
}

pub(crate) fn matrix_timeline_media_descriptor(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
) -> Result<ffi::MatrixTimelineMediaDescriptor, String> {
    let descriptor =
        matrix_backend::runtime::timeline_media_descriptor(handle_id, item_id, source_key)?;
    Ok(ffi::MatrixTimelineMediaDescriptor {
        source_key: descriptor.source_key,
        encrypted: descriptor.encrypted,
    })
}

pub(crate) fn matrix_register_timeline_media_proxy_url(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
    file_extension: &str,
) -> Result<String, String> {
    matrix_backend::runtime::register_timeline_media_proxy_url(
        handle_id,
        item_id,
        source_key,
        file_extension,
    )
}

pub(crate) fn matrix_unregister_timeline_media_proxy_url(handle_id: u64, url: &str) {
    matrix_backend::runtime::unregister_timeline_media_proxy_url(handle_id, url);
}

pub(crate) fn matrix_stop_media_proxy(handle_id: u64) {
    matrix_backend::runtime::stop_media_proxy(handle_id)
}

pub(crate) fn matrix_start_backend_sync(handle_id: u64) -> Result<(), String> {
    matrix_backend::runtime::start_sync(handle_id)
}
