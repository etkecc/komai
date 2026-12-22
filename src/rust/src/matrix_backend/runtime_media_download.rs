// SPDX-FileCopyrightText: Komai Contributors
//
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Full-file timeline media download with observable progress, into memory
// (images) or straight to a file (played media, Save As).  matrix-sdk's
// `get_media_content` is all-or-nothing, holds the whole file in memory and
// gives the UI only an indeterminate spinner.  These downloads stream the body
// chunk by chunk, publishing (received, total) into a registry the C++ side
// polls via `active_timeline_media_download_progress`.

use std::io::{Read, Seek, Write};
use std::path::Path;

use std::borrow::Cow;

use matrix_sdk::ruma::api::{
    Metadata, OutgoingRequestExt,
    auth_scheme::SendAccessToken,
    client::{authenticated_media, media},
    error::IntoHttpError,
};
use matrix_sdk::ruma::IdParseError;
use matrix_sdk_base::media::store::IgnoreMediaRetentionPolicy;

use super::*;
use super::media_proxy::media_throttle_kbps;
use super::timeline_snapshot::{find_media_request, media_source_key};

/// In-flight download progress, keyed by `"{handle_id}:{item_id}"`.
/// Values are `(received_bytes, total_bytes)`; `total_bytes` is 0 while
/// unknown.  Entries exist only while a download is running.
fn download_progress_registry() -> &'static Mutex<HashMap<String, (u64, u64)>> {
    static REGISTRY: OnceLock<Mutex<HashMap<String, (u64, u64)>>> = OnceLock::new();
    REGISTRY.get_or_init(|| Mutex::new(HashMap::new()))
}

fn progress_key(handle_id: u64, item_id: &str) -> String {
    format!("{handle_id}:{item_id}")
}

fn set_progress(key: &str, received: u64, total: u64) {
    download_progress_registry()
        .lock()
        .expect("poisoned media download progress registry mutex")
        .insert(key.to_owned(), (received, total));
}

/// Removes the registry entry when the download ends, on every exit path.
struct ProgressEntryGuard {
    key: String,
}

impl Drop for ProgressEntryGuard {
    fn drop(&mut self) {
        download_progress_registry()
            .lock()
            .expect("poisoned media download progress registry mutex")
            .remove(&self.key);
    }
}

pub fn active_timeline_media_download_progress(handle_id: u64, item_id: &str) -> (u64, u64) {
    download_progress_registry()
        .lock()
        .expect("poisoned media download progress registry mutex")
        .get(&progress_key(handle_id, item_id.trim()))
        .copied()
        .unwrap_or((0, 0))
}

/// What a caller needs to name and fetch an item's full file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MatrixTimelineMediaDescriptor {
    /// `media_source_key()` of the media; full-file fetches given this key
    /// return exactly that media, whatever the item shows by then.
    pub source_key: String,
    pub encrypted: bool,
}

/// Describes the source behind `source_key`, or, without a key, the item's
/// current media.
pub fn timeline_media_descriptor(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
) -> Result<MatrixTimelineMediaDescriptor, String> {
    let media_request = timeline_media_request(handle_id, item_id.trim(), source_key.trim())?;
    Ok(MatrixTimelineMediaDescriptor {
        source_key: media_source_key(&media_request.source),
        encrypted: matches!(media_request.source, MediaSource::Encrypted(_)),
    })
}

/// See `find_media_request()`; an error when the handle has no such media.
fn timeline_media_request(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
) -> Result<MatrixTimelineMediaRequest, String> {
    if item_id.is_empty() {
        return Err("cannot fetch matrix-sdk timeline media without an item id".to_owned());
    }
    backend_handles()
        .lock()
        .expect("poisoned matrix backend handle registry mutex")
        .get(&handle_id)
        .and_then(|handle| {
            find_media_request(
                &handle
                    .room_timeline_media_lookup
                    .lock()
                    .expect("poisoned matrix room timeline media lookup mutex"),
                item_id,
                source_key,
            )
        })
        .ok_or_else(|| {
            format!(
                "matrix-sdk backend runtime handle {handle_id} has no timeline media for item '{item_id}' (source '{source_key}')"
            )
        })
}

/// The handle's client, the media `source_key` names (the item's current media
/// without a key) and the SDK media-store request for its full file.
fn full_file_request(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
) -> Result<(Client, MatrixTimelineMediaRequest, MediaRequestParameters), String> {
    ensure_handle_auth_usable(handle_id)?;
    let client = client_for_handle(handle_id)?;
    let media_request = timeline_media_request(handle_id, item_id, source_key)?;
    // The same request `get_media_content(request, true)` would build for the
    // full-size file, so these paths share its SDK media-store cache entries.
    let request = MediaRequestParameters {
        source: media_request.source.clone(),
        format: MediaFormat::File,
    };
    Ok((client, media_request, request))
}

/// The full file of the media `source_key` names (the item's current media
/// without a key). `item_id` keys the progress registry.
pub async fn fetch_active_room_timeline_media_content_with_progress(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
) -> Result<Vec<u8>, String> {
    let item_id = item_id.trim();
    let (client, media_request, request) = full_file_request(handle_id, item_id, source_key.trim())?;

    if let Some(content) = cached_media_content(&client, &request).await
        && !content.is_empty()
    {
        tracing::info!(
            handle_id,
            item_id,
            size = content.len(),
            "media download: served from SDK media store cache"
        );
        return Ok(content);
    }

    let mut content = Vec::new();
    stream_media_body(handle_id, item_id, &client, &media_request, |chunk, total| {
        if content.is_empty() {
            // Capped: the total can come from unvalidated event data.
            content.reserve(total.min(64 * 1024 * 1024) as usize);
        }
        content.extend_from_slice(chunk);
        Ok(())
    })
    .await?;

    let content = match &media_request.source {
        MediaSource::Encrypted(file) => {
            let content_len = content.len();
            let mut cursor = std::io::Cursor::new(content);
            let mut reader = matrix_sdk_base::crypto::AttachmentDecryptor::new(
                &mut cursor,
                file.as_ref().clone().into(),
            )
            .map_err(|e| format!("failed to set up media decryption: {e}"))?;
            // Decrypted size equals the encrypted size rounded down to the
            // cipher block, so this capacity is exact enough.
            let mut decrypted = Vec::with_capacity(content_len);
            reader
                .read_to_end(&mut decrypted)
                .map_err(|e| format!("failed to decrypt media: {e}"))?;
            decrypted
        }
        MediaSource::Plain(_) => content,
    };
    // Callers cache what they get (animated images in the timeline media
    // cache), where an empty file would pass for the media.
    if content.is_empty() {
        return Err("media download returned no data".to_owned());
    }

    store_media_content(&client, &request, &content).await;

    Ok(content)
}

/// Writes the full file of the media `source_key` names (the item's current
/// media without a key) to `dest`, an entry of the timeline media cache,
/// without holding it in memory.
///
/// The body goes into a `partial-XXXXXX` file beside `dest` (encrypted media:
/// ciphertext into an unnamed temporary file, then decrypted into it, the hash
/// checked at the end), which is renamed to `dest` once complete, so `dest`
/// only ever holds a whole file. The file is owner-only on Unix (Windows
/// applies the directory's ACL). A complete file already at `dest` is kept:
/// another player published the same source meanwhile, and may be playing
/// it. Nothing goes into the SDK media store: `dest` is the copy later reads
/// use.
///
/// The file I/O is synchronous: FFI callers drive this future with
/// `block_on` on their own worker thread, not on a runtime worker.
pub async fn download_active_room_timeline_media_to_file(
    handle_id: u64,
    item_id: &str,
    source_key: &str,
    dest: &Path,
) -> Result<(), String> {
    let item_id = item_id.trim();
    let (client, media_request, request) = full_file_request(handle_id, item_id, source_key.trim())?;
    let (Some(dir), Some(file_name)) = (dest.parent(), dest.file_name()) else {
        return Err(format!("invalid media destination '{}'", dest.display()));
    };
    // On Windows a verbatim (`\\?\`) path, which file APIs accept past
    // MAX_PATH; the no-replace publish passes it to MoveFileExW as is.
    let dir = dir
        .canonicalize()
        .map_err(|e| format!("media destination folder '{}': {e}", dir.display()))?;
    let dir = dir.as_path();
    let dest = &dir.join(file_name);
    let mut staging = create_staging_file(dir)?;
    let write_error = |e: std::io::Error| format!("failed to write media file: {e}");

    if let Some(content) = cached_media_content(&client, &request).await {
        tracing::info!(
            handle_id,
            item_id,
            size = content.len(),
            "media download: served from SDK media store cache"
        );
        staging.write_all(&content).map_err(write_error)?;
    } else {
        match &media_request.source {
            MediaSource::Plain(_) => {
                stream_media_body(handle_id, item_id, &client, &media_request, |chunk, _| {
                    staging.write_all(chunk).map_err(write_error)
                })
                .await?;
            }
            MediaSource::Encrypted(file) => {
                let mut ciphertext = tempfile::tempfile_in(dir).map_err(|e| {
                    format!("failed to create a media file in '{}': {e}", dir.display())
                })?;
                stream_media_body(handle_id, item_id, &client, &media_request, |chunk, _| {
                    ciphertext.write_all(chunk).map_err(write_error)
                })
                .await?;
                ciphertext.rewind().map_err(write_error)?;
                let mut reader = matrix_sdk_base::crypto::AttachmentDecryptor::new(
                    &mut ciphertext,
                    file.as_ref().clone().into(),
                )
                .map_err(|e| format!("failed to set up media decryption: {e}"))?;
                // The reader fails at EOF on a hash mismatch.
                let mut buffer = vec![0u8; 64 * 1024];
                loop {
                    let read = reader
                        .read(&mut buffer)
                        .map_err(|e| format!("failed to decrypt media: {e}"))?;
                    if read == 0 {
                        break;
                    }
                    staging.write_all(&buffer[..read]).map_err(write_error)?;
                }
            }
        }
    }

    staging.as_file().sync_all().map_err(write_error)?;
    let size = staging.as_file().metadata().map_err(write_error)?.len();
    if size == 0 {
        return Err("media download returned no data".to_owned());
    }
    // Closes the file; the path guard still deletes it until it is renamed.
    publish_media_file(staging.into_temp_path(), dest)?;
    tracing::info!(handle_id, item_id, size, "media download: written to file");
    Ok(())
}

/// A new, empty, owner-only (on Unix) `partial-XXXXXX` file in `dir`, deleted
/// when dropped. A visible name, so the media cache purge (which skips dot
/// files) collects what a crash leaves behind. Opened plainly (`create_new`),
/// without the temporary-file attributes `tempfile` would set on Windows,
/// since this file becomes the cache entry.
fn create_staging_file(dir: &Path) -> Result<tempfile::NamedTempFile, String> {
    tempfile::Builder::new()
        .prefix("partial-")
        .rand_bytes(6)
        .make_in(dir, |path| {
            let mut options = std::fs::OpenOptions::new();
            options.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                options.mode(0o600);
            }
            options.open(path)
        })
        .map_err(|e| format!("failed to create a media file in '{}': {e}", dir.display()))
}

/// Publishes `staging` as `dest` without replacing a file already there
/// (atomically), and takes a complete file found there as the result. The
/// staging file is deleted unless it became `dest`.
fn publish_media_file(staging: tempfile::TempPath, dest: &Path) -> Result<(), String> {
    match staging.persist_noclobber(dest) {
        Ok(()) => Ok(()),
        Err(e) if is_complete_file(dest) => {
            tracing::info!(
                "media download: kept the file already at '{}' ({})",
                dest.display(),
                e.error
            );
            Ok(())
        }
        Err(e) => Err(format!(
            "failed to move the media file into '{}': {}",
            dest.display(),
            e.error
        )),
    }
}

/// A readable, non-empty regular file.
fn is_complete_file(path: &Path) -> bool {
    std::fs::File::open(path)
        .and_then(|file| file.metadata())
        .is_ok_and(|metadata| metadata.is_file() && metadata.len() > 0)
}

/// The media's download response: status 200, from the endpoint matrix-sdk
/// would use (authenticated when the server supports it, else the legacy one,
/// which like matrix-sdk gets no access token). On an authenticated
/// endpoint's `M_UNKNOWN_TOKEN` 401 it retries once, as matrix-sdk's own
/// requests do: with the current access token if the session rotated it
/// meanwhile, else after refreshing it. Unlike matrix-sdk it does not report
/// a rejected refresh as a session end; the next SDK request does. Failures
/// to connect, 5xx and 429 responses are retried a few times.
async fn send_media_download_request(
    client: &Client,
    mxc_uri: &MxcUri,
) -> Result<reqwest::Response, String> {
    let (url, authenticated) = media_download_url(client, mxc_uri).await?;
    let mut retried = false;
    let mut transient_failures = 0;
    loop {
        let access_token = if authenticated {
            Some(
                client
                    .access_token()
                    .ok_or_else(|| "no access token available for media download".to_owned())?,
            )
        } else {
            None
        };
        let mut request = client
            .http_client()
            .raw()
            .get(&url)
            // Same rationale as the media proxy: matrix-sdk's shared HTTP client
            // has a ~30s request timeout that would abort a slow/large download
            // mid-body.  Media downloads can legitimately take much longer.
            .timeout(Duration::from_secs(3600));
        if let Some(access_token) = &access_token {
            request = request.bearer_auth(access_token);
        }
        let response = match request.send().await {
            Ok(response) => response,
            Err(e)
                if (e.is_connect() || e.is_timeout())
                    && wait_before_retry(&mut transient_failures, None).await =>
            {
                continue;
            }
            Err(e) => return Err(format!("media download request failed: {e}")),
        };
        let status = response.status();
        if status.is_server_error() || status == reqwest::StatusCode::TOO_MANY_REQUESTS {
            let requested = requested_retry_delay(response).await;
            if wait_before_retry(&mut transient_failures, requested).await {
                continue;
            }
            return Err(format!("media download failed with HTTP {status}"));
        }
        if let Some(access_token) = access_token
            && status == reqwest::StatusCode::UNAUTHORIZED
            && !retried
        {
            if !is_unknown_token_error(&error_body_start(response).await) {
                return Err(format!("media download failed with HTTP {status}"));
            }
            retried = true;
            if client.access_token().as_deref() == Some(access_token.as_str()) {
                client.refresh_access_token().await.map_err(|e| {
                    format!("failed to refresh the access token for media download: {e}")
                })?;
            }
            continue;
        }
        // Not any 2xx: a 206 or 204 would not be the whole file.
        if status != reqwest::StatusCode::OK {
            return Err(format!("media download failed with HTTP {status}"));
        }
        return Ok(response);
    }
}

/// Like matrix-sdk, a few retries with backoff (1, 2, 4 s) for a homeserver
/// that is briefly unreachable, overloaded, rate limiting or restarting,
/// waiting longer when the server asks to. False once the retries are used
/// up, or when the server asks for more than a minute.
async fn wait_before_retry(transient_failures: &mut u32, requested: Option<Duration>) -> bool {
    let Some(delay) = retry_delay(*transient_failures, requested) else {
        return false;
    };
    tokio::time::sleep(delay).await;
    *transient_failures += 1;
    true
}

fn retry_delay(transient_failures: u32, requested: Option<Duration>) -> Option<Duration> {
    const MAX_DELAY: Duration = Duration::from_secs(60);
    if transient_failures >= 3 || requested.is_some_and(|delay| delay > MAX_DELAY) {
        return None;
    }
    let backoff = Duration::from_secs(1 << transient_failures);
    Some(requested.map_or(backoff, |delay| delay.max(backoff)))
}

/// The delay an error response asks for: its Retry-After header (seconds or
/// an HTTP date) or, for a rate limit, the Matrix error's `retry_after_ms`.
async fn requested_retry_delay(response: reqwest::Response) -> Option<Duration> {
    let header = response
        .headers()
        .get(reqwest::header::RETRY_AFTER)
        .and_then(|value| value.to_str().ok())
        .and_then(parse_retry_after);
    if header.is_some() || response.status() != reqwest::StatusCode::TOO_MANY_REQUESTS {
        return header;
    }
    retry_after_ms(&error_body_start(response).await)
}

fn parse_retry_after(value: &str) -> Option<Duration> {
    let value = value.trim();
    value.parse().map(Duration::from_secs).ok().or_else(|| {
        let date = httpdate::parse_http_date(value).ok()?;
        Some(
            date.duration_since(std::time::SystemTime::now())
                .unwrap_or_default(),
        )
    })
}

fn retry_after_ms(body: &str) -> Option<Duration> {
    serde_json::from_str::<serde_json::Value>(body)
        .ok()?
        .get("retry_after_ms")?
        .as_u64()
        .map(Duration::from_millis)
}

/// The first few KiB of an error response's body, read within a few
/// seconds: enough for a Matrix error, without buffering whatever page a
/// proxy sends, or waiting on a stalled one.
async fn error_body_start(response: reqwest::Response) -> String {
    const LIMIT: usize = 4096;
    let mut body = Vec::new();
    let mut stream = response.bytes_stream();
    let _ = tokio::time::timeout(Duration::from_secs(5), async {
        while body.len() < LIMIT
            && let Some(Ok(chunk)) = stream.next().await
        {
            body.extend_from_slice(&chunk[..chunk.len().min(LIMIT - body.len())]);
        }
    })
    .await;
    String::from_utf8_lossy(&body).into_owned()
}

/// The download URL for `mxc_uri`, built by ruma for the endpoint and version
/// path matrix-sdk would pick (`media.rs`, `fetch_media_content_with_config`),
/// and whether that endpoint is the authenticated one.
async fn media_download_url(
    client: &Client,
    mxc_uri: &MxcUri,
) -> Result<(String, bool), String> {
    let supported_versions = client
        .supported_versions()
        .await
        .map_err(|e| format!("failed to get the homeserver's supported versions: {e}"))?;
    let homeserver = client.homeserver();
    let invalid_uri = |e: IdParseError| format!("invalid media URI '{mxc_uri}': {e}");
    let build_error = |e: IntoHttpError| format!("failed to build the media download request: {e}");
    let authenticated =
        authenticated_media::get_content::v1::Request::PATH_BUILDER.is_supported(&supported_versions);
    let url =
        if authenticated {
            // Only the URL is used; the token is sent with each attempt.
            authenticated_media::get_content::v1::Request::from_uri(mxc_uri)
                .map_err(invalid_uri)?
                .try_into_http_request::<Vec<u8>>(
                    homeserver.as_str(),
                    SendAccessToken::Always(""),
                    Cow::Borrowed(&supported_versions),
                )
                .map_err(build_error)?
                .uri()
                .to_string()
        } else {
            #[allow(deprecated)]
            media::get_content::v3::Request::from_url(mxc_uri)
                .map_err(invalid_uri)?
                .try_into_http_request::<Vec<u8>>(
                    homeserver.as_str(),
                    SendAccessToken::None,
                    Cow::Borrowed(&supported_versions),
                )
                .map_err(build_error)?
                .uri()
                .to_string()
        };
    Ok((url, authenticated))
}

/// Whether a 401 body is the Matrix `M_UNKNOWN_TOKEN` error.
fn is_unknown_token_error(body: &str) -> bool {
    serde_json::from_str::<serde_json::Value>(body)
        .ok()
        .and_then(|value| value.get("errcode")?.as_str().map(|code| code == "M_UNKNOWN_TOKEN"))
        .unwrap_or(false)
}

/// Downloads the media's body (still encrypted, if so) from the homeserver,
/// handing each chunk to `sink` with the expected total size (0 if unknown)
/// and publishing progress for `item_id` while it runs.
async fn stream_media_body(
    handle_id: u64,
    item_id: &str,
    client: &Client,
    media_request: &MatrixTimelineMediaRequest,
    mut sink: impl FnMut(&[u8], u64) -> Result<(), String>,
) -> Result<(), String> {
    let mxc_uri = match &media_request.source {
        MediaSource::Plain(uri) => uri,
        MediaSource::Encrypted(file) => &file.url,
    };

    let key = progress_key(handle_id, item_id);
    let _progress_guard = ProgressEntryGuard { key: key.clone() };

    let response = send_media_download_request(client, mxc_uri).await?;

    // Prefer the response's Content-Length; Synapse's chunked 200 omits it,
    // so fall back to the size advertised in the event's media info (which
    // may be absent or wrong — the receiving loop keeps total >= received).
    let content_length = response.content_length();
    let mut total = content_length
        .filter(|&len| len > 0)
        .unwrap_or(media_request.size_bytes);

    let throttle_kbps = media_throttle_kbps();
    tracing::info!(
        handle_id,
        item_id,
        total,
        throttle_kbps,
        "media download: starting progress-tracked fetch"
    );
    set_progress(&key, 0, total);
    let mut received: u64 = 0;
    let mut body = response.bytes_stream();
    while let Some(chunk) = body.next().await {
        let chunk = chunk.map_err(|e| format!("media download stream error: {e}"))?;
        sink(&chunk, total)?;
        received += chunk.len() as u64;
        total = total.max(received);
        set_progress(&key, received, total);
        // Optional: pace the download to simulate a slow homeserver
        // (KOMAI_DEBUG_MEDIA_THROTTLE_KBPS), same knob as the media proxy.
        if let Some(kbps) = throttle_kbps {
            let ms = (chunk.len() as u64 * 1000) / (kbps * 1024).max(1);
            if ms > 0 {
                tokio::time::sleep(Duration::from_millis(ms)).await;
            }
        }
    }

    if let Some(expected) = content_length
        && received != expected
    {
        return Err(format!(
            "media download ended after {received} of {expected} bytes"
        ));
    }

    tracing::info!(
        handle_id,
        item_id,
        received,
        "media download: progress-tracked fetch complete"
    );
    Ok(())
}

/// Reads the SDK media store; any error is logged and treated as a miss.
async fn cached_media_content(
    client: &Client,
    request: &MediaRequestParameters,
) -> Option<Vec<u8>> {
    match client.media_store().lock().await {
        Ok(store) => match store.get_media_content(request).await {
            Ok(content) => content,
            Err(e) => {
                tracing::warn!("media download: SDK media store read failed: {e}");
                None
            }
        },
        Err(e) => {
            tracing::warn!("media download: SDK media store lock failed: {e}");
            None
        }
    }
}

/// Persists the downloaded media into the SDK media store — the same cache
/// `get_media_content(request, true)` populates — so later fetches of this
/// item (save-as, image provider) are served locally.  Best-effort.
async fn store_media_content(client: &Client, request: &MediaRequestParameters, content: &[u8]) {
    match client.media_store().lock().await {
        Ok(store) => {
            if let Err(e) = store
                .add_media_content(request, content.to_vec(), IgnoreMediaRetentionPolicy::No)
                .await
            {
                tracing::warn!("media download: SDK media store write failed: {e}");
            }
        }
        Err(e) => {
            tracing::warn!("media download: SDK media store lock failed: {e}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn staging_with(dir: &Path, content: &[u8]) -> tempfile::TempPath {
        let mut staging = create_staging_file(dir).expect("staging file");
        staging.write_all(content).expect("write staging file");
        staging.into_temp_path()
    }

    #[test]
    fn staging_file_is_visible_and_private() {
        let dir = tempfile::tempdir().expect("temp dir");
        let staging = create_staging_file(dir.path()).expect("staging file");
        let name = staging.path().file_name().unwrap().to_string_lossy().into_owned();
        assert!(name.starts_with("partial-"), "{name}");
        assert_eq!(name.len(), "partial-".len() + 6, "{name}");
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = staging.as_file().metadata().unwrap().permissions().mode();
            assert_eq!(mode & 0o777, 0o600);
        }
        let path = staging.path().to_owned();
        drop(staging);
        assert!(!path.exists(), "an abandoned staging file is deleted");
    }

    #[test]
    fn publish_creates_the_file() {
        let dir = tempfile::tempdir().expect("temp dir");
        let dest = dir.path().join("media");
        let staging = staging_with(dir.path(), b"new");
        let staging_path = staging.to_path_buf();
        publish_media_file(staging, &dest).expect("published");
        assert_eq!(std::fs::read(&dest).unwrap(), b"new");
        assert!(!staging_path.exists());
    }

    #[test]
    fn publish_keeps_the_first_complete_file() {
        let dir = tempfile::tempdir().expect("temp dir");
        let dest = dir.path().join("media");
        std::fs::write(&dest, b"first").unwrap();
        let staging = staging_with(dir.path(), b"second");
        let staging_path = staging.to_path_buf();
        publish_media_file(staging, &dest).expect("existing file kept");
        assert_eq!(std::fs::read(&dest).unwrap(), b"first");
        assert!(!staging_path.exists());
    }

    #[test]
    fn failed_publish_deletes_the_staging_file() {
        // An empty file is not a complete one, and is not replaced.
        let dir = tempfile::tempdir().expect("temp dir");
        let dest = dir.path().join("media");
        std::fs::write(&dest, b"").unwrap();
        let staging = staging_with(dir.path(), b"new");
        let staging_path = staging.to_path_buf();
        assert!(publish_media_file(staging, &dest).is_err());
        assert!(!staging_path.exists());
    }

    #[test]
    fn retry_delays_are_read_in_every_form() {
        assert_eq!(parse_retry_after(" 30 "), Some(Duration::from_secs(30)));
        let in_a_minute = httpdate::fmt_http_date(
            std::time::SystemTime::now() + Duration::from_secs(90),
        );
        let delay = parse_retry_after(&in_a_minute).expect("HTTP date");
        assert!(delay > Duration::from_secs(80) && delay <= Duration::from_secs(90), "{delay:?}");
        assert_eq!(
            parse_retry_after("Wed, 21 Oct 2015 07:28:00 GMT"),
            Some(Duration::ZERO)
        );
        assert_eq!(parse_retry_after("soon"), None);
        assert_eq!(
            retry_after_ms(r#"{"errcode":"M_LIMIT_EXCEEDED","retry_after_ms":30000}"#),
            Some(Duration::from_secs(30))
        );
        assert_eq!(retry_after_ms("Too Many Requests"), None);
    }

    #[test]
    fn retries_back_off_and_stop() {
        let secs = Duration::from_secs;
        assert_eq!(retry_delay(0, None), Some(secs(1)));
        assert_eq!(retry_delay(1, None), Some(secs(2)));
        assert_eq!(retry_delay(2, Some(secs(1))), Some(secs(4)));
        assert_eq!(retry_delay(1, Some(secs(30))), Some(secs(30)));
        assert_eq!(retry_delay(0, Some(secs(61))), None);
        assert_eq!(retry_delay(3, None), None);
    }

    #[test]
    fn only_unknown_token_errors_are_retried() {
        assert!(is_unknown_token_error(
            r#"{"errcode":"M_UNKNOWN_TOKEN","error":"Access token has expired","soft_logout":true}"#
        ));
        assert!(!is_unknown_token_error(r#"{"errcode":"M_MISSING_TOKEN","error":"x"}"#));
        assert!(!is_unknown_token_error("Unauthorized"));
        assert!(!is_unknown_token_error(""));
    }
}
