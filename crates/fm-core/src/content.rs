//! Immutable retained content, published before any SQLite reference to it.
//!
//! Message sources, authored attachments and draft parts live under `<profile>/blobs`,
//! each named by the lowercase hex SHA-256 of its bytes. A blob is written to
//! a `.stage-*` file, flushed, then renamed into place, so a name is only ever
//! visible with complete bytes; SQL rows that reference it commit afterwards.
//! Every read re-verifies size and hash and refuses symlinks, Windows reparse
//! points and anything that is not a regular file. Files handed to other
//! applications are verified copies under `<profile>/exports`, never the
//! retained original, and they carry the system's downloaded-from-the-internet
//! mark. Received attachments are extracted from their verified original MIME
//! on demand; exports are disposable and size-budgeted. Image previews are
//! PNGs the engine decoded and re-encoded, never the sender's bytes.
use crate::{
    attachment_content::{self, SourcePart},
    err, id, Result, Store,
};
use base16ct::HexDisplay;
use fm_mail::attached::AttachedFile;
use rusqlite::OptionalExtension;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Mutex;

#[cfg(test)]
#[path = "content_cache_tests.rs"]
mod cache_tests;

/// Largest single blob, in bytes: the largest message source Gmail can
/// deliver. Larger content fails with `content_too_large` before anything is
/// written.
pub const MAX_BLOB_BYTES: u64 = fm_google::gmail_api::MAX_RAW_MIME as u64;
static STAGE_SEQUENCE: AtomicU64 = AtomicU64::new(0);
// Serializes only the final rename, across every store in the process.
static BLOB_PUBLICATION: Mutex<()> = Mutex::new(());
// Cache publication and eviction share a lock so pruning never sees a half export.
static EXPORT_IO: Mutex<()> = Mutex::new(());
static EXPORT_SWEEPS: Mutex<Option<std::collections::HashMap<PathBuf, std::time::Instant>>> =
    Mutex::new(None);
const EXPORT_CACHE_BYTES: u64 = 512 * 1024 * 1024;
const EXPORT_GRACE: std::time::Duration = std::time::Duration::from_secs(300);
// Exported copies verified in this process, with the size and modification
// time they had then. A copy unchanged since is not hashed again, so showing
// a large attachment a second time costs no full read.
static VERIFIED_EXPORTS: Mutex<
    Option<std::collections::HashMap<PathBuf, (u64, std::time::SystemTime)>>,
> = Mutex::new(None);

fn export_stamp(path: &Path) -> Option<(u64, std::time::SystemTime)> {
    let metadata = fs::symlink_metadata(path).ok()?;
    metadata
        .is_file()
        .then(|| metadata.modified().ok().map(|at| (metadata.len(), at)))
        .flatten()
}
fn export_known(path: &Path) -> bool {
    let stamp = export_stamp(path);
    stamp.is_some()
        && VERIFIED_EXPORTS
            .lock()
            .ok()
            .and_then(|known| known.as_ref().and_then(|map| map.get(path).copied()))
            == stamp
}
fn remember_export(path: &Path) {
    if let (Some(stamp), Ok(mut known)) = (export_stamp(path), VERIFIED_EXPORTS.lock()) {
        let known = known.get_or_insert_with(Default::default);
        if known.len() >= 4096 {
            known.clear();
        }
        known.insert(path.to_owned(), stamp);
    }
}

/// A handle to a profile's blob directory, with no SQLite connection or
/// credentials.
///
/// It is cheap to clone and safe to use off the writer, so work such as
/// building a draft's MIME or reading a frozen upload can stage and verify
/// content while the [`Store`] keeps serving requests.
#[derive(Clone)]
pub struct BlobStore {
    pub(crate) profile: PathBuf,
}

impl BlobStore {
    /// Same as [`Store::stage_blob`].
    pub fn stage_blob(&self, bytes: &[u8]) -> Result<String> {
        stage_blob(&self.profile, bytes)
    }

    /// Same as [`Store::verified_blob`].
    pub fn verified_blob(&self, hash: &str, size: u64) -> Result<PathBuf> {
        verified_blob(&self.profile, hash, size)
    }

    /// Read and verify the exact bytes from one handle, with a bounded allocation.
    pub(crate) fn read_verified(&self, hash: &str, size: u64) -> Result<Vec<u8>> {
        validate_hash(hash)?;
        if size > MAX_BLOB_BYTES {
            return Err(unavailable());
        }
        let path = blob_directory(&self.profile, false)
            .map_err(|_| unavailable())?
            .join(hash);
        let file = open_regular(&path).map_err(|_| unavailable())?;
        if file.metadata()?.len() != size {
            return Err(unavailable());
        }
        let mut bytes = Vec::with_capacity(size as usize);
        file.take(size + 1)
            .read_to_end(&mut bytes)
            .map_err(|_| unavailable())?;
        if bytes.len() as u64 != size
            || format!("{:x}", HexDisplay(&Sha256::digest(&bytes))) != hash
        {
            return Err(unavailable());
        }
        reject_non_regular(&fs::symlink_metadata(&path).map_err(|_| unavailable())?)?;
        Ok(bytes)
    }

    pub(crate) fn export_attachment(&self, hash: &str, size: u64, name: &str) -> Result<PathBuf> {
        export_verified_attachment(&self.profile, hash, size, name)
    }

    pub(crate) fn export_part(
        &self,
        hash: &str,
        size: u64,
        name: &str,
        source: Option<&SourcePart>,
    ) -> Result<PathBuf> {
        export_content(&self.profile, hash, size, name, source)
    }

    /// Prune old disposable exports off the writer. Recently handed-out paths
    /// have a grace period; locked files are retried on the next sweep.
    pub fn prune_exports(&self) -> Result<()> {
        let _guard = EXPORT_IO.lock().map_err(|_| unavailable())?;
        prune_exports(&self.profile, EXPORT_CACHE_BYTES, EXPORT_GRACE)
    }
}

/// Deletes the blob `hash` if present. The caller must already have removed
/// every SQL reference to it; a missing file is not an error.
pub(crate) fn remove_unused_blob(profile: &Path, hash: &str) -> Result<()> {
    validate_hash(hash)?;
    let directory = blob_directory(profile, false)?;
    let path = directory.join(hash);
    match fs::symlink_metadata(&path) {
        Ok(metadata) => {
            reject_non_regular(&metadata)?;
            fs::remove_file(path)?;
            sync_directory(&directory)?;
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    Ok(())
}

impl Store {
    /// Returns a [`BlobStore`] for this profile that can be moved to another
    /// thread.
    pub fn google_blob_store(&self) -> BlobStore {
        BlobStore {
            profile: self.profile.clone(),
        }
    }
    /// Cheap list coverage check; content use still requires full hash verification.
    pub(crate) fn blob_present(&self, hash: &str) -> bool {
        if validate_hash(hash).is_err() {
            return false;
        }
        let Ok(directory) = blob_directory(&self.profile, false) else {
            return false;
        };
        fs::symlink_metadata(directory.join(hash)).is_ok_and(|metadata| {
            reject_non_regular(&metadata).is_ok() && metadata.len() <= MAX_BLOB_BYTES
        })
    }

    /// Writes and flushes `bytes`, publishes them as a blob and returns its
    /// SHA-256 hex name.
    ///
    /// Call it before the SQL transaction that references the hash. It is
    /// idempotent: existing content with the same hash is verified and reused,
    /// and fails with `content_unavailable` if that file is corrupt. Content
    /// over `MAX_BLOB_BYTES` fails with `content_too_large`. An interrupted
    /// write can leave a `.stage-*` orphan, which never counts as available.
    pub fn stage_blob(&self, bytes: &[u8]) -> Result<String> {
        stage_blob(&self.profile, bytes)
    }

    /// Returns the path of blob `hash` after checking it is a regular file of
    /// exactly `expected_size` bytes whose SHA-256 matches.
    ///
    /// Content is resolved only by a validated hash, never by a caller-supplied
    /// filename. Missing, altered or mismatched content fails with
    /// `content_unavailable`. The file is read in full on every call.
    pub fn verified_blob(&self, hash: &str, expected_size: u64) -> Result<PathBuf> {
        verified_blob(&self.profile, hash, expected_size)
    }

    pub(crate) fn export_attachment(&self, hash: &str, size: u64, name: &str) -> Result<PathBuf> {
        self.export_verified_attachment(hash, size, name)
    }
}

fn stage_blob(profile: &Path, bytes: &[u8]) -> Result<String> {
    if bytes.len() as u64 > MAX_BLOB_BYTES {
        return Err(err(
            "content_too_large",
            "Retained content exceeds the size limit",
        ));
    }
    let hash = format!("{:x}", HexDisplay(&Sha256::digest(bytes)));
    let directory = blob_directory(profile, true)?;
    let destination = directory.join(&hash);
    match fs::symlink_metadata(&destination) {
        Ok(_) => {
            verified_blob(profile, &hash, bytes.len() as u64)?;
            return Ok(hash);
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    let (temporary, mut file) = create_stage(&directory)?;
    file.write_all(bytes)?;
    file.sync_all()?;
    drop(file);
    // Background preparation may race another immutable publication. Hold
    // only the final name publication, never input hashing or file writes.
    {
        let _publication = BLOB_PUBLICATION.lock().map_err(|_| unavailable())?;
        match fs::symlink_metadata(&destination) {
            Ok(_) => fs::remove_file(&temporary)?,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                fs::rename(&temporary, &destination)?;
                sync_directory(&directory)?;
            }
            Err(error) => return Err(error.into()),
        }
    }
    verified_blob(profile, &hash, bytes.len() as u64)?;
    Ok(hash)
}

/// Resolve content only by a validated hash, never by an untrusted filename.
fn verified_blob(profile: &Path, hash: &str, expected_size: u64) -> Result<PathBuf> {
    validate_hash(hash)?;
    if expected_size > MAX_BLOB_BYTES {
        return Err(unavailable());
    }
    let path = blob_directory(profile, false)
        .map_err(|_| unavailable())?
        .join(hash);
    verify_file(&path, hash, expected_size)?;
    Ok(path)
}

impl Store {
    fn export_verified_attachment(&self, hash: &str, size: u64, name: &str) -> Result<PathBuf> {
        export_verified_attachment(&self.profile, hash, size, name)
    }
}

fn export_verified_attachment(
    profile: &Path,
    hash: &str,
    size: u64,
    name: &str,
) -> Result<PathBuf> {
    export_content(profile, hash, size, name, None)
}

fn export_content(
    profile: &Path,
    hash: &str,
    size: u64,
    name: &str,
    part: Option<&SourcePart>,
) -> Result<PathBuf> {
    export_from(profile, hash, size, name, || {
        Ok(if let Some(part) = part {
            let bytes = attachment_content::read(
                &BlobStore {
                    profile: profile.to_owned(),
                },
                hash,
                size,
                Some(part),
            )?;
            Box::new(std::io::Cursor::new(bytes)) as Box<dyn Read>
        } else {
            let source = blob_directory(profile, false)
                .map_err(|_| unavailable())?
                .join(hash);
            let file = open_regular(&source).map_err(|_| unavailable())?;
            if file.metadata()?.len() != size {
                return Err(unavailable());
            }
            Box::new(file)
        })
    })
}

/// Exports a decrypted attachment held in memory, under the same
/// verification as retained content, to `<profile>/decrypted/exports`, which
/// the engine empties whenever it starts or stops.
pub(crate) fn export_bytes(
    profile: &Path,
    hash: &str,
    name: &str,
    bytes: &[u8],
) -> Result<PathBuf> {
    let root = private_directory(profile, crate::pgp::DECRYPTED_DIR, true)?;
    export_from(&root, hash, bytes.len() as u64, name, || {
        Ok(Box::new(std::io::Cursor::new(bytes)) as Box<dyn Read + '_>)
    })
}

fn export_from<'a>(
    profile: &Path,
    hash: &str,
    size: u64,
    name: &str,
    open: impl FnOnce() -> Result<Box<dyn Read + 'a>>,
) -> Result<PathBuf> {
    let _guard = EXPORT_IO.lock().map_err(|_| unavailable())?;
    validate_hash(hash)?;
    if size > MAX_BLOB_BYTES {
        return Err(unavailable());
    }
    let exports = private_directory(profile, "exports", true)?;
    let directory = private_directory(&exports, hash, true)?;
    let destination = directory.join(safe_export_name(name));
    match fs::symlink_metadata(&destination) {
        Ok(_) => {
            if !export_known(&destination) {
                verify_file(&destination, hash, size)?;
                remember_export(&destination);
            }
            mark_downloaded(&destination)?;
            touch_export(&destination);
            maybe_prune_exports(profile);
            return Ok(destination);
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    // One pass: the content is hashed while it is copied, so the copy is
    // exactly the verified bytes.
    let mut input = open()?;
    let (temporary, mut file) = create_stage(&directory)?;
    let mut digest = Sha256::new();
    let mut buffer = vec![0u8; 256 * 1024];
    let mut copied = 0u64;
    loop {
        let count = input.read(&mut buffer).map_err(|_| unavailable())?;
        if count == 0 {
            break;
        }
        copied += count as u64;
        if copied > size {
            break;
        }
        digest.update(&buffer[..count]);
        file.write_all(&buffer[..count])?;
    }
    if copied != size || format!("{:x}", HexDisplay(&digest.finalize())) != hash {
        drop(file);
        let _ = fs::remove_file(&temporary);
        return Err(unavailable());
    }
    file.sync_all()?;
    drop(file);
    let published = {
        let _publication = BLOB_PUBLICATION.lock().map_err(|_| unavailable())?;
        match fs::symlink_metadata(&destination) {
            Ok(_) => {
                fs::remove_file(&temporary)?;
                false
            }
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                fs::rename(&temporary, &destination)?;
                sync_directory(&directory)?;
                true
            }
            Err(error) => return Err(error.into()),
        }
    };
    // Another export won the race: its copy is checked like any other.
    if !published {
        verify_file(&destination, hash, size)?;
    }
    mark_downloaded(&destination)?;
    touch_export(&destination);
    maybe_prune_exports(profile);
    Ok(destination)
}

/// Marks a file handed to other applications as downloaded from the
/// internet, so the system checks it before anything in it runs: the
/// quarantine flag on macOS (Gatekeeper), the Internet zone on Windows
/// (SmartScreen, Office Protected View). Linux has no such mark. A mark
/// already present is kept, with any approval the person gave it.
pub(crate) fn mark_downloaded(path: &Path) -> Result<()> {
    #[cfg(target_os = "macos")]
    {
        use std::os::unix::ffi::OsStrExt;
        let name = c"com.apple.quarantine";
        let file =
            std::ffi::CString::new(path.as_os_str().as_bytes()).map_err(|_| unavailable())?;
        // SAFETY: `file` and `name` are NUL-terminated and outlive the call; a
        // null buffer of length 0 only asks whether the attribute exists.
        let present = unsafe {
            libc::getxattr(
                file.as_ptr(),
                name.as_ptr(),
                std::ptr::null_mut(),
                0,
                0,
                libc::XATTR_NOFOLLOW,
            )
        } >= 0;
        if !present {
            let seconds = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map_or(0, |elapsed| elapsed.as_secs());
            // The layout browsers write: downloaded, not yet approved, by this app.
            let value = format!("0081;{seconds:08x};fuckMail;");
            // SAFETY: as above; `value` is a live buffer of `value.len()` bytes.
            let status = unsafe {
                libc::setxattr(
                    file.as_ptr(),
                    name.as_ptr(),
                    value.as_ptr().cast(),
                    value.len(),
                    0,
                    libc::XATTR_NOFOLLOW,
                )
            };
            if status != 0 {
                return Err(std::io::Error::last_os_error().into());
            }
        }
    }
    #[cfg(windows)]
    {
        let mut stream = path.as_os_str().to_owned();
        stream.push(":Zone.Identifier");
        fs::write(stream, "[ZoneTransfer]\r\nZoneId=3\r\n")?;
    }
    #[cfg(not(any(target_os = "macos", windows)))]
    let _ = path;
    Ok(())
}

fn touch_export(path: &Path) {
    if let Ok(file) = open_regular_with_write(path, true) {
        let _ = file.set_modified(std::time::SystemTime::now());
    }
    remember_export(path);
}

fn maybe_prune_exports(profile: &Path) {
    let Ok(mut sweeps) = EXPORT_SWEEPS.lock() else {
        return;
    };
    let sweeps = sweeps.get_or_insert_with(Default::default);
    if sweeps
        .get(profile)
        .is_some_and(|at| at.elapsed().as_secs() < 60)
    {
        return;
    }
    if sweeps.len() > 64 {
        sweeps.clear();
    }
    sweeps.insert(profile.to_owned(), std::time::Instant::now());
    let _ = prune_exports(profile, EXPORT_CACHE_BYTES, EXPORT_GRACE);
}

fn prune_exports(profile: &Path, budget: u64, grace: std::time::Duration) -> Result<()> {
    if !profile.join("exports").exists() {
        return Ok(());
    }
    let root = private_directory(profile, "exports", false)?;
    let mut files = Vec::new();
    let mut total = 0u64;
    for folder in fs::read_dir(&root)? {
        let folder = folder?;
        let name = folder.file_name();
        let Some(name) = name.to_str().filter(|name| validate_hash(name).is_ok()) else {
            continue;
        };
        let Ok(directory) = private_directory(&root, name, false) else {
            continue;
        };
        for entry in fs::read_dir(directory)? {
            let entry = entry?;
            let metadata = fs::symlink_metadata(entry.path())?;
            if reject_non_regular(&metadata).is_err() {
                continue;
            }
            let modified = metadata.modified()?;
            total = total.saturating_add(metadata.len());
            files.push((modified, metadata.len(), entry.path()));
        }
    }
    files.sort_by_key(|(modified, _, _)| *modified);
    for (modified, size, path) in files {
        if total <= budget {
            break;
        }
        if modified.elapsed().unwrap_or_default() < grace {
            continue;
        }
        if fs::remove_file(&path).is_ok() {
            total = total.saturating_sub(size);
            if let Ok(mut known) = VERIFIED_EXPORTS.lock() {
                if let Some(known) = known.as_mut() {
                    known.remove(&path);
                }
            }
            if let Some(parent) = path.parent() {
                let _ = fs::remove_dir(parent);
            }
        }
    }
    Ok(())
}
impl Store {
    /// Describes one attachment of `account`. When its content is `available`,
    /// the reply adds `path`, a verified copy under `exports/` named after the
    /// attachment, and `sha256`.
    ///
    /// Fails with `not_found` for an unknown account or attachment and with
    /// `content_unavailable` when the retained bytes no longer verify.
    #[cfg(test)]
    pub(crate) fn attachment(&self, account: &str, attachment_id: &str) -> Result<Value> {
        self.attachment_plan(account, attachment_id)?.export()
    }

    /// The store half of [`Store::attachment`]: its description, and the
    /// retained content to copy, which [`AttachmentPlan::export`] does off
    /// the writer.
    ///
    /// With `preview: true`, an available image instead gains `preview_path`,
    /// `width` and `height`: a PNG decoded and re-encoded by the engine, or
    /// `preview_error` (`unsupported`, `too_large`, `invalid`) when it cannot
    /// be shown.
    pub fn attachment_begin(&self, account: &str, params: &Value) -> Result<AttachmentPlan> {
        crate::fields(params, &["id", "preview"])?;
        let preview = match params.get("preview") {
            None => false,
            Some(Value::Bool(preview)) => *preview,
            Some(_) => return Err(err("invalid_request", "preview must be true or false")),
        };
        let mut plan = self.attachment_plan(account, crate::string(params, "id")?)?;
        plan.preview = preview;
        Ok(plan)
    }

    fn attachment_plan(&self, account: &str, attachment_id: &str) -> Result<AttachmentPlan> {
        id(account)?;
        id(attachment_id)?;
        let (outer, inside) = fm_mail::attached::split_id(attachment_id);
        if !inside.is_empty() {
            // A file inside an attached email: the message's own attachment,
            // and the way down from there.
            let mut plan = self.attachment_plan(account, outer)?;
            plan.result = json!({"account":account,"id":attachment_id,"message_id":plan.result["message_id"],"mime_type":plan.result["mime_type"],"state":plan.result["state"]});
            plan.inside = inside;
            return Ok(plan);
        }
        if let Some(part) = crate::pgp::DecryptedPart::parse(attachment_id) {
            let source: String = self
                .db
                .query_row(
                    "SELECT source_hash FROM messages WHERE account=?1 AND id=?2",
                    [account, part.message.as_str()],
                    |r| r.get(0),
                )
                .optional()?
                .ok_or_else(|| err("not_found", "Attachment does not exist in this account"))?;
            let result = json!({"account":account,"id":attachment_id,"message_id":part.message,"name":"","mime_type":"","size":part.size,"state":"available"});
            return Ok(AttachmentPlan {
                result,
                export: None,
                preview: false,
                inside: Vec::new(),
                decrypted: Some(Box::new((
                    self.google_blob_store(),
                    source,
                    part,
                    self.pgp_read_keys()?,
                ))),
            });
        }
        let row = self.db.query_row(
            "SELECT message_id,name,mime_type,size,state,blob_hash FROM attachments WHERE account=?1 AND id=?2",
            [account, attachment_id],
            |row| Ok((row.get::<_, Option<String>>(0)?, row.get::<_, String>(1)?, row.get::<_, String>(2)?, row.get::<_, i64>(3)?, row.get::<_, String>(4)?, row.get::<_, String>(5)?)),
        ).optional()?.ok_or_else(|| err("not_found", "Attachment does not exist in this account"))?;
        let (message_id, name, mime_type, size, state, hash) = row;
        let result = json!({"account":account,"id":attachment_id,"message_id":message_id,"name":name,"mime_type":mime_type,"size":size,"state":state});
        let export = if state == "available" {
            let size = u64::try_from(size).map_err(|_| unavailable())?;
            Some((
                self.google_blob_store(),
                hash,
                size,
                name,
                self.attachment_source(account, attachment_id)?,
            ))
        } else {
            None
        };
        Ok(AttachmentPlan {
            result,
            export,
            preview: false,
            inside: Vec::new(),
            decrypted: None,
        })
    }
}

/// One attachment's description and, when its content is here, what
/// [`AttachmentPlan::export`] copies out.
pub struct AttachmentPlan {
    result: Value,
    export: Option<(BlobStore, String, u64, String, Option<SourcePart>)>,
    preview: bool,
    /// The way down to a file inside an attached email; empty for the
    /// message's own attachments.
    inside: Vec<usize>,
    /// A file inside an encrypted message: the source to decrypt, which part,
    /// and the keys.
    #[allow(clippy::type_complexity)]
    decrypted: Option<
        Box<(
            BlobStore,
            String,
            crate::pgp::DecryptedPart,
            crate::pgp::ReadKeys,
        )>,
    >,
}

/// Largest attachment read for a preview; bigger files show their type only.
const MAX_PREVIEW_BYTES: u64 = 64 * 1024 * 1024;

/// A file read into memory, and whether it came from decrypting, so it must
/// stay out of the caches that outlive the engine.
pub(crate) struct OpenedFile {
    pub file: AttachedFile,
    pub decrypted: bool,
}

impl AttachmentPlan {
    /// The account and attachment id this plan reads.
    pub(crate) fn identity(&self) -> (String, String) {
        let text = |key: &str| self.result[key].as_str().unwrap_or_default().to_owned();
        (text("account"), text("id"))
    }

    fn profile(&self) -> Result<&Path> {
        match (&self.decrypted, &self.export) {
            (Some(decrypted), _) => Ok(&decrypted.0.profile),
            (None, Some((blobs, ..))) => Ok(&blobs.profile),
            (None, None) => Err(unavailable()),
        }
    }

    /// Reads the file, verified against its message's source. Runs off the
    /// writer.
    pub(crate) fn open(&self) -> Result<OpenedFile> {
        let decrypted = self.decrypted.is_some();
        let outer = if let Some(decrypted) = &self.decrypted {
            let (blobs, source, part, keys) = &**decrypted;
            let raw = crate::local_content::read_source(blobs, source)?;
            let (name, mime_type, bytes) = crate::pgp::decrypted_part(keys, raw, part)?;
            AttachedFile {
                name,
                mime_type,
                bytes,
            }
        } else if let Some((blobs, hash, size, name, source)) = &self.export {
            AttachedFile {
                name: name.clone(),
                mime_type: self.result["mime_type"]
                    .as_str()
                    .unwrap_or_default()
                    .to_owned(),
                bytes: attachment_content::read(blobs, hash, *size, source.as_ref())?,
            }
        } else {
            return Err(unavailable());
        };
        let file = crate::attached_message::inside(outer, &self.inside)?;
        Ok(OpenedFile { file, decrypted })
    }

    /// Adds `path`, a verified copy under `exports/` named after the
    /// attachment, and `sha256` to an available attachment's description.
    /// Runs off the writer; a copy already verified in this process is not
    /// read again.
    pub fn export(self) -> Result<Value> {
        if self.decrypted.is_some() || (!self.inside.is_empty() && self.export.is_some()) {
            return self.export_opened();
        }
        let mut result = self.result;
        if let (true, Some((blobs, hash, size, name, source))) = (self.preview, &self.export) {
            preview(&mut result, blobs, hash, *size, name, source.as_ref())?;
            return Ok(result);
        }
        if let Some((blobs, hash, size, name, source)) = self.export {
            // External editors receive a verified copy with a usable extension,
            // never the immutable retained original or a client-selected path.
            let path = export_content(&blobs.profile, &hash, size, &name, source.as_ref())?;
            result["path"] = json!(path.to_str().ok_or_else(unavailable)?);
            result["sha256"] = json!(hash);
        }
        Ok(result)
    }

    /// [`AttachmentPlan::export`] for a file that exists only inside another:
    /// in an encrypted message or an attached email.
    fn export_opened(self) -> Result<Value> {
        let OpenedFile { file, decrypted } = self.open()?;
        let profile = self.profile()?.to_owned();
        let mut result = self.result;
        let hash = format!("{:x}", HexDisplay(&Sha256::digest(&file.bytes)));
        result["name"] = json!(file.name);
        result["mime_type"] = json!(file.mime_type);
        result["size"] = json!(file.bytes.len());
        if !self.preview {
            let path = if decrypted {
                export_bytes(&profile, &hash, &file.name, &file.bytes)?
            } else {
                export_from(&profile, &hash, file.bytes.len() as u64, &file.name, || {
                    Ok(Box::new(std::io::Cursor::new(&file.bytes)) as Box<dyn Read + '_>)
                })?
            };
            result["path"] = json!(path.to_str().ok_or_else(unavailable)?);
            result["sha256"] = json!(hash);
            return Ok(result);
        }
        let account = result["account"].as_str().unwrap_or_default().to_owned();
        let cache = crate::view_cache::ViewCache::new(&profile);
        let key = crate::view_cache::key(&["attachment-preview", &hash]);
        let cached = if decrypted {
            cache.cached_decrypted(&key)
        } else {
            cache.cached_image(&account, &key)
        };
        let (path, width, height) = match cached {
            Some(hit) => hit,
            None if file.bytes.len() as u64 > MAX_PREVIEW_BYTES => {
                result["preview_error"] = json!("too_large");
                return Ok(result);
            }
            None => match fm_mail::image_view::normalize_image(&file.bytes) {
                Ok(image) => {
                    let path = if decrypted {
                        cache.store_decrypted(&key, &image.png)?
                    } else {
                        cache.store_image(&account, &key, &image.png)?
                    };
                    (path, image.width, image.height)
                }
                Err(error) => {
                    result["preview_error"] = json!(error.code());
                    return Ok(result);
                }
            },
        };
        result["preview_path"] = json!(path.to_str().ok_or_else(unavailable)?);
        result["width"] = json!(width);
        result["height"] = json!(height);
        Ok(result)
    }
}

/// Adds an image attachment's engine-made PNG to `result`. The GUI decodes
/// only this PNG, never the sender's bytes, as with inline images.
fn preview(
    result: &mut Value,
    blobs: &BlobStore,
    hash: &str,
    size: u64,
    name: &str,
    source: Option<&SourcePart>,
) -> Result<()> {
    let account = result["account"].as_str().unwrap_or_default().to_owned();
    let cache = crate::view_cache::ViewCache::new(&blobs.profile);
    let key = crate::view_cache::key(&["attachment-preview", hash]);
    let (path, width, height) = match cache.cached_image(&account, &key) {
        Some(hit) => hit,
        None if size > MAX_PREVIEW_BYTES => {
            result["preview_error"] = json!("too_large");
            return Ok(());
        }
        None => {
            let bytes = attachment_content::read_cached(blobs, hash, size, name, source)?;
            match fm_mail::image_view::normalize_image(&bytes) {
                Ok(image) => (
                    cache.store_image(&account, &key, &image.png)?,
                    image.width,
                    image.height,
                ),
                Err(error) => {
                    result["preview_error"] = json!(error.code());
                    return Ok(());
                }
            }
        }
    };
    result["preview_path"] = json!(path.to_str().ok_or_else(unavailable)?);
    result["width"] = json!(width);
    result["height"] = json!(height);
    Ok(())
}

fn unavailable() -> crate::CoreError {
    err(
        "content_unavailable",
        "Retained content is missing, incomplete or failed verification",
    )
}

fn validate_hash(hash: &str) -> Result<()> {
    if hash.len() != 64
        || !hash
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
    {
        return Err(unavailable());
    }
    Ok(())
}

fn blob_directory(profile: &Path, create: bool) -> Result<PathBuf> {
    private_directory(profile, "blobs", create)
}

/// Returns the canonical path of `parent/child`, optionally creating it with
/// owner-only permissions on Unix. Fails if either is a symlink, reparse point
/// or not a directory.
pub(crate) fn private_directory(parent: &Path, child: &str, create: bool) -> Result<PathBuf> {
    reject_non_directory(&fs::symlink_metadata(parent)?)?;
    let directory = parent.join(child);
    if create {
        #[cfg(unix)]
        let builder = {
            use std::os::unix::fs::DirBuilderExt;
            let mut builder = fs::DirBuilder::new();
            builder.mode(0o700);
            builder
        };
        #[cfg(not(unix))]
        let builder = fs::DirBuilder::new();
        match builder.create(&directory) {
            Ok(()) => sync_directory(parent)?,
            Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(error) => return Err(error.into()),
        }
    }
    reject_non_directory(&fs::symlink_metadata(&directory)?)?;
    Ok(fs::canonicalize(directory)?)
}

fn verify_file(path: &Path, hash: &str, expected_size: u64) -> Result<()> {
    validate_hash(hash)?;
    if expected_size > MAX_BLOB_BYTES {
        return Err(unavailable());
    }
    let mut file = open_regular(path).map_err(|_| unavailable())?;
    if file.metadata()?.len() != expected_size {
        return Err(unavailable());
    }
    let mut digest = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let count = file.read(&mut buffer).map_err(|_| unavailable())?;
        if count == 0 {
            break;
        }
        total = total.checked_add(count as u64).ok_or_else(unavailable)?;
        if total > expected_size {
            return Err(unavailable());
        }
        digest.update(&buffer[..count]);
    }
    if total != expected_size || format!("{:x}", HexDisplay(&digest.finalize())) != hash {
        return Err(unavailable());
    }
    // Clients must remain inside the private profile permission boundary during
    // their subsequent open. Same-user software can edit an exported copy later.
    reject_non_regular(&fs::symlink_metadata(path).map_err(|_| unavailable())?)
}

fn safe_export_name(original: &str) -> String {
    // Treat provider metadata as a display name, never a filesystem path. Keep a
    // short ordinary extension for native application association and derive the
    // rest, including a name digest, to avoid platform aliases/collisions.
    let basename = original.rsplit(['/', '\\']).next().unwrap_or("");
    let (stem, extension) = match basename.rsplit_once('.') {
        Some((stem, extension))
            if !extension.is_empty()
                && extension.len() <= 16
                && extension.bytes().all(|byte| byte.is_ascii_alphanumeric()) =>
        {
            (stem, Some(extension))
        }
        _ => (basename, None),
    };
    let mut safe = String::new();
    for character in stem.chars() {
        let character = if character.is_alphanumeric() || matches!(character, '-' | '_' | ' ') {
            character
        } else {
            '_'
        };
        if safe.len() + character.len_utf8() > 96 {
            break;
        }
        safe.push(character);
    }
    let safe = safe.trim();
    let suffix = format!("{:x}", HexDisplay(&Sha256::digest(original.as_bytes())));
    let mut name = format!(
        "attachment-{}-{}",
        if safe.is_empty() { "file" } else { safe },
        &suffix[..12]
    );
    if let Some(extension) = extension {
        name.push('.');
        name.push_str(extension);
    }
    name
}

fn reject_non_directory(metadata: &fs::Metadata) -> Result<()> {
    if metadata.file_type().is_symlink() || !metadata.is_dir() || is_reparse_point(metadata) {
        return Err(unavailable());
    }
    Ok(())
}

fn reject_non_regular(metadata: &fs::Metadata) -> Result<()> {
    if metadata.file_type().is_symlink() || !metadata.is_file() || is_reparse_point(metadata) {
        return Err(unavailable());
    }
    Ok(())
}

#[cfg(windows)]
fn is_reparse_point(metadata: &fs::Metadata) -> bool {
    use std::os::windows::fs::MetadataExt;
    metadata.file_attributes() & 0x400 != 0
}
#[cfg(not(windows))]
fn is_reparse_point(_: &fs::Metadata) -> bool {
    false
}

/// Opens `path` for reading only if it is a regular file, checking both before
/// and after the open so a file swapped for a link in between is refused.
pub(crate) fn open_regular(path: &Path) -> Result<File> {
    open_regular_with_write(path, false)
}

fn open_regular_with_write(path: &Path, writable: bool) -> Result<File> {
    reject_non_regular(&fs::symlink_metadata(path)?)?;
    let mut options = OpenOptions::new();
    options.read(true).write(writable);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        options.custom_flags(0x00200000); // FILE_FLAG_OPEN_REPARSE_POINT
    }
    let file = options.open(path)?;
    reject_non_regular(&file.metadata()?)?;
    Ok(file)
}

/// Creates a new, uniquely named `.stage-*` file in `directory` for writing.
/// The name combines process ID, clock and a counter; it never overwrites.
pub(crate) fn create_stage(directory: &Path) -> Result<(PathBuf, File)> {
    let epoch = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(|_| {
            err(
                "storage_error",
                "System clock cannot name content staging file",
            )
        })?
        .as_nanos();
    for _ in 0..32 {
        let sequence = STAGE_SEQUENCE.fetch_add(1, Ordering::Relaxed);
        let name = format!(".stage-{}-{epoch}-{sequence}", std::process::id());
        let path = directory.join(name);
        let mut options = OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o600);
        }
        match options.open(&path) {
            Ok(file) => return Ok((path, file)),
            Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(error.into()),
        }
    }
    Err(err(
        "storage_error",
        "Could not create a unique content staging file",
    ))
}

/// Flushes a directory entry change, such as a rename, to disk.
#[cfg(unix)]
pub(crate) fn sync_directory(directory: &Path) -> Result<()> {
    File::open(directory)?.sync_all()?;
    Ok(())
}
#[cfg(not(unix))]
pub(crate) fn sync_directory(_: &Path) -> Result<()> {
    // std exposes atomic same-volume rename and file flushing on Windows, but no
    // portable directory fsync, so the rename's durability rests on the
    // filesystem's own metadata journaling.
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use rusqlite::Connection;

    fn store(profile: &Path) -> Store {
        fs::create_dir_all(profile).unwrap();
        let mut db = Connection::open_in_memory().unwrap();
        db.execute_batch(include_str!("fresh-schema.sql")).unwrap();
        db.execute_batch(crate::queries::STATE_LOG_SQL).unwrap();
        Store {
            mail_changes: crate::queries::MailChanges::install(&mut db).unwrap(),
            db,
            profile: profile.to_owned(),
            _lock: File::create(profile.join("content-test.lock")).unwrap(),
            projection_cache: Default::default(),
            coverage_cache: Default::default(),
            sent_counts: Default::default(),
            model_progress_cache: Default::default(),
            conversation_cache: Default::default(),
            planner_refreshed_at: Default::default(),
            state_scans: Default::default(),
            pgp_kek: std::sync::Arc::new(crate::pgp::NoKeychain),
        }
    }

    fn add_attachment(store: &Store, account: &str, hash: &str, size: i64, state: &str) {
        store
            .db
            .execute(
                "INSERT INTO accounts(id,name,email,provider) VALUES(?1,?1,?1,'synthetic')",
                [account],
            )
            .unwrap();
        store
            .db
            .execute(
                "INSERT INTO conversations(account,id,subject) VALUES(?1,'thread','subject')",
                [account],
            )
            .unwrap();
        store.db.execute("INSERT INTO messages(account,id,conversation_id,remote_id,sender_name,sender_email,recipient,subject,body,sent_at,unread,starred,inbox,sent,source_hash) VALUES(?1,'message','thread','message','Sender','sender@example.test','recipient@example.test','subject','body','2026-09-11T09:00:00Z',1,0,1,0,?2)", [account, hash]).unwrap();
        store.db.execute("INSERT INTO attachments VALUES(?1,'attachment','message','name.txt','text/plain',?2,?3,?4)", rusqlite::params![account,size,state,hash]).unwrap();
    }

    #[test]
    fn content_is_published_verified_and_idempotent() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let bytes = b"Exact authored source\n\0\xff";
        let hash = store.stage_blob(bytes).unwrap();
        assert!(store.blob_present(&hash));
        assert!(!store.blob_present("../store.sqlite3"));
        assert_eq!(hash, format!("{:x}", HexDisplay(&Sha256::digest(bytes))));
        let path = store.verified_blob(&hash, bytes.len() as u64).unwrap();
        assert!(path.is_absolute());
        assert_eq!(fs::read(&path).unwrap(), bytes);
        assert_eq!(store.stage_blob(bytes).unwrap(), hash);
        assert_eq!(fs::read_dir(path.parent().unwrap()).unwrap().count(), 1);
        let empty = store.stage_blob(b"").unwrap();
        assert_eq!(
            fs::metadata(store.verified_blob(&empty, 0).unwrap())
                .unwrap()
                .len(),
            0
        );
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                fs::metadata(&path).unwrap().permissions().mode() & 0o777,
                0o600
            );
            assert_eq!(
                fs::metadata(path.parent().unwrap())
                    .unwrap()
                    .permissions()
                    .mode()
                    & 0o777,
                0o700
            );
        }
    }

    #[test]
    fn interrupted_orphans_are_never_available_or_removed_by_later_staging() {
        let temp = tempfile::tempdir().unwrap();
        let profile = temp.path().join("profile");
        let initial = store(&profile);
        let directory = blob_directory(&profile, true).unwrap();
        let orphan = directory.join(".stage-interrupted");
        fs::write(&orphan, b"partial").unwrap();
        drop(initial);
        let reopened = store(&profile);
        let hash = reopened.stage_blob(b"complete").unwrap();
        assert_eq!(
            fs::read(reopened.verified_blob(&hash, 8).unwrap()).unwrap(),
            b"complete"
        );
        assert_eq!(fs::read(&orphan).unwrap(), b"partial");
        assert!(reopened.verified_blob(".stage-interrupted", 7).is_err());
    }

    #[test]
    fn missing_corrupt_wrong_size_and_invalid_hash_are_rejected() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"original").unwrap();
        let path = store.verified_blob(&hash, 8).unwrap();
        assert_eq!(
            store.verified_blob(&hash, 9).unwrap_err().code,
            "content_unavailable"
        );
        fs::write(&path, b"modified").unwrap();
        assert_eq!(
            store.verified_blob(&hash, 8).unwrap_err().code,
            "content_unavailable"
        );
        assert!(store.stage_blob(b"original").is_err());
        assert_eq!(fs::read(&path).unwrap(), b"modified");
        fs::remove_file(path).unwrap();
        assert!(!store.blob_present(&hash));
        assert!(store.verified_blob(&hash, 8).is_err());
        for invalid in [
            "../store.sqlite3",
            "",
            &hash.to_uppercase(),
            &"f".repeat(63),
        ] {
            assert_eq!(
                store.verified_blob(invalid, 8).unwrap_err().code,
                "content_unavailable"
            );
        }
        assert!(store.verified_blob(&hash, MAX_BLOB_BYTES + 1).is_err());
    }

    #[test]
    fn attachment_lookup_is_account_scoped_and_checks_content_before_returning_path() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"available bytes").unwrap();
        add_attachment(&store, "work", &hash, 15, "available");
        add_attachment(&store, "personal", &hash, 15, "partial");
        add_attachment(&store, "other", &hash, 15, "missing");
        let available = store.attachment("work", "attachment").unwrap();
        assert_eq!(available["sha256"], hash);
        assert!(available["path"].as_str().is_some());
        let exported = Path::new(available["path"].as_str().unwrap());
        assert_eq!(exported.extension().unwrap(), "txt");
        assert!(exported.starts_with(fs::canonicalize(store.profile.join("exports")).unwrap()));
        assert_ne!(exported, store.verified_blob(&hash, 15).unwrap());
        assert_eq!(
            store.attachment("work", "attachment").unwrap()["path"],
            available["path"]
        );
        assert!(store.attachment("personal", "attachment").unwrap()["path"].is_null());
        assert!(store.attachment("other", "attachment").unwrap()["path"].is_null());
        assert_eq!(
            store.attachment("unknown", "attachment").unwrap_err().code,
            "not_found"
        );
        assert_eq!(
            store.attachment("work", "unknown").unwrap_err().code,
            "not_found"
        );
        fs::write(available["path"].as_str().unwrap(), b"changed").unwrap();
        assert_eq!(
            fs::read(store.verified_blob(&hash, 15).unwrap()).unwrap(),
            b"available bytes"
        );
        assert_eq!(
            store.attachment("work", "attachment").unwrap_err().code,
            "content_unavailable"
        );
    }

    #[test]
    fn export_names_cannot_choose_paths_or_reserved_device_names() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"attachment").unwrap();
        add_attachment(&store, "work", &hash, 10, "available");
        let sentinel = temp.path().join("outside.txt");
        fs::write(&sentinel, b"never replace me").unwrap();
        let names = [
            "../../outside.txt",
            "C:\\Windows\\outside.txt",
            "CON.txt",
            "AUX",
            "..",
            "/etc/passwd",
            "财务 — отчет.PDF",
            "same?.txt",
            "same*.txt",
        ];
        let mut paths = std::collections::BTreeSet::new();
        for name in names {
            store
                .db
                .execute(
                    "UPDATE attachments SET name=?1 WHERE account='work'",
                    [name],
                )
                .unwrap();
            let reply = store.attachment("work", "attachment").unwrap();
            assert_eq!(reply["name"], name);
            let path = PathBuf::from(reply["path"].as_str().unwrap());
            assert!(path.starts_with(fs::canonicalize(store.profile.join("exports")).unwrap()));
            assert!(path
                .file_name()
                .unwrap()
                .to_str()
                .unwrap()
                .starts_with("attachment-"));
            assert_eq!(fs::read(&path).unwrap(), b"attachment");
            assert!(paths.insert(path));
        }
        assert_eq!(fs::read(sentinel).unwrap(), b"never replace me");
        let long = format!("{}.pdf", "🦀".repeat(500));
        let path = store.export_attachment(&hash, 10, &long).unwrap();
        assert_eq!(path.extension().unwrap(), "pdf");
        assert!(path.file_name().unwrap().len() < 180);
    }

    #[cfg(target_os = "macos")]
    fn quarantine(path: &Path) -> Option<String> {
        use std::os::unix::ffi::OsStrExt;
        let file = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
        let mut value = vec![0u8; 256];
        // SAFETY: NUL-terminated strings and a live buffer of `value.len()` bytes.
        let read = unsafe {
            libc::getxattr(
                file.as_ptr(),
                c"com.apple.quarantine".as_ptr(),
                value.as_mut_ptr().cast(),
                value.len(),
                0,
                0,
            )
        };
        (read >= 0).then(|| String::from_utf8_lossy(&value[..read as usize]).into_owned())
    }

    #[test]
    fn exports_are_marked_downloaded_and_keep_an_existing_mark() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"invoice").unwrap();
        let path = store.export_attachment(&hash, 7, "invoice.pkg").unwrap();
        #[cfg(target_os = "macos")]
        {
            use std::os::unix::ffi::OsStrExt;
            let mark = quarantine(&path).expect("an export carries the quarantine flag");
            assert!(
                mark.starts_with("0081;") && mark.ends_with(";fuckMail;"),
                "{mark}"
            );
            let file = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
            // An export made before marks existed gains one when reused.
            // SAFETY: NUL-terminated strings that outlive the call.
            unsafe { libc::removexattr(file.as_ptr(), c"com.apple.quarantine".as_ptr(), 0) };
            assert_eq!(quarantine(&path), None);
            store.export_attachment(&hash, 7, "invoice.pkg").unwrap();
            assert!(quarantine(&path).is_some());
            // An approval given in Gatekeeper survives opening it again.
            let approved = "0041;00000000;fuckMail;";
            // SAFETY: as above; `approved` is a live buffer of its length.
            unsafe {
                libc::setxattr(
                    file.as_ptr(),
                    c"com.apple.quarantine".as_ptr(),
                    approved.as_ptr().cast(),
                    approved.len(),
                    0,
                    0,
                )
            };
            store.export_attachment(&hash, 7, "invoice.pkg").unwrap();
            assert_eq!(quarantine(&path).unwrap(), approved);
        }
        #[cfg(windows)]
        {
            let mut stream = path.as_os_str().to_owned();
            stream.push(":Zone.Identifier");
            assert!(fs::read_to_string(stream).unwrap().contains("ZoneId=3"));
        }
        #[cfg(not(any(target_os = "macos", windows)))]
        assert!(path.is_file());
    }

    #[test]
    fn image_previews_are_engine_made_pngs_and_other_bytes_are_refused() {
        use base64::Engine;
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let png = base64::engine::general_purpose::STANDARD
            .decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNkYAAAAAYAAjCB0C8AAAAASUVORK5CYII=")
            .unwrap();
        let hash = store.stage_blob(&png).unwrap();
        add_attachment(&store, "work", &hash, png.len() as i64, "available");
        let preview = store
            .attachment_begin("work", &json!({"id":"attachment","preview":true}))
            .unwrap()
            .export()
            .unwrap();
        let path = Path::new(preview["preview_path"].as_str().unwrap());
        assert!(path.starts_with(fs::canonicalize(store.profile.join("cache")).unwrap()));
        assert!(fs::read(path).unwrap().starts_with(b"\x89PNG"));
        assert_eq!(
            (&preview["width"], &preview["height"]),
            (&json!(1), &json!(1))
        );
        assert!(preview["path"].is_null());
        // A second preview reuses the cached PNG.
        let again = store
            .attachment_begin("work", &json!({"id":"attachment","preview":true}))
            .unwrap()
            .export()
            .unwrap();
        assert_eq!(again["preview_path"], preview["preview_path"]);
        let text = store.stage_blob(b"plain words").unwrap();
        add_attachment(&store, "personal", &text, 11, "available");
        let refused = store
            .attachment_begin("personal", &json!({"id":"attachment","preview":true}))
            .unwrap()
            .export()
            .unwrap();
        assert_eq!(refused["preview_error"], "unsupported");
        assert!(refused["preview_path"].is_null());
        assert_eq!(
            store
                .attachment_begin("work", &json!({"id":"attachment","preview":"yes"}))
                .err()
                .unwrap()
                .code,
            "invalid_request"
        );
    }

    #[cfg(unix)]
    #[test]
    fn exported_copy_and_export_directory_symlinks_are_rejected() {
        use std::os::unix::fs::symlink;
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"original").unwrap();
        let path = store.export_attachment(&hash, 8, "notes.txt").unwrap();
        let outside = temp.path().join("outside.txt");
        fs::write(&outside, b"original").unwrap();
        fs::remove_file(&path).unwrap();
        symlink(&outside, &path).unwrap();
        assert!(store.export_attachment(&hash, 8, "notes.txt").is_err());
        fs::remove_file(path).unwrap();
        fs::remove_dir(store.profile.join("exports").join(&hash)).unwrap();
        fs::remove_dir(store.profile.join("exports")).unwrap();
        let directory = temp.path().join("outside-directory");
        fs::create_dir(&directory).unwrap();
        symlink(&directory, store.profile.join("exports")).unwrap();
        assert!(store.export_attachment(&hash, 8, "notes.txt").is_err());
        assert_eq!(fs::read_dir(directory).unwrap().count(), 0);
        assert_eq!(
            fs::read(store.verified_blob(&hash, 8).unwrap()).unwrap(),
            b"original"
        );
    }

    #[test]
    fn over_limit_content_is_rejected_before_creating_storage() {
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        assert_eq!(
            store
                .stage_blob(&vec![0; MAX_BLOB_BYTES as usize + 1])
                .unwrap_err()
                .code,
            "content_too_large"
        );
        assert!(!store.profile.join("blobs").exists());
    }

    #[cfg(unix)]
    #[test]
    fn linked_blob_and_linked_content_directory_are_rejected() {
        use std::os::unix::fs::symlink;
        let temp = tempfile::tempdir().unwrap();
        let store = store(&temp.path().join("profile"));
        let hash = store.stage_blob(b"verified").unwrap();
        let path = store.verified_blob(&hash, 8).unwrap();
        let outside = temp.path().join("outside");
        fs::rename(&path, &outside).unwrap();
        symlink(&outside, &path).unwrap();
        assert!(!store.blob_present(&hash));
        assert!(store.verified_blob(&hash, 8).is_err());
        assert!(store.stage_blob(b"verified").is_err());
        fs::remove_file(&path).unwrap();
        fs::remove_dir(store.profile.join("blobs")).unwrap();
        let linked_directory = temp.path().join("external-blobs");
        fs::create_dir(&linked_directory).unwrap();
        symlink(&linked_directory, store.profile.join("blobs")).unwrap();
        assert!(store.stage_blob(b"verified").is_err());
        assert!(store.verified_blob(&hash, 8).is_err());
        assert_eq!(fs::read_dir(linked_directory).unwrap().count(), 0);
    }
}
