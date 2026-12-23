//! An email attached to another email, read for display. Its bytes come from
//! the outer message's verified source, one level at a time.
//!
//! Whoever attached it could have written any sender, date or
//! `Authentication-Results`, so nothing here vouches for it: the reply carries
//! no sender check, invitation or unsubscribe option, and an encrypted one is
//! not decrypted.
use crate::content::AttachmentPlan;
use crate::message_source::{address_rows, bounded_at, fit_reply};
use crate::{err, CoreError, Result, Store};
use base16ct::HexDisplay;
use fm_google::transport::CancellationToken;
use fm_mail::attached::{self, AttachedError};
use mail_parser::{Message, MessagePart};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};

/// Longest text returned, in bytes.
const MAX_TEXT: usize = 256 * 1024;

fn failure(error: AttachedError) -> CoreError {
    match error {
        AttachedError::NotAnEmail => err(
            "not_an_email",
            "This file can't be read as an email. You can still download it.",
        ),
        AttachedError::NotFound => err("not_found", "This file is not in the attached email"),
        AttachedError::TooDeep => err(
            "too_deep",
            "This email is inside too many others to open here. You can still download it.",
        ),
    }
}

/// The file `path` leads to inside `file`; see [`attached::descend`].
pub fn inside(file: attached::AttachedFile, path: &[usize]) -> Result<attached::AttachedFile> {
    attached::descend(file, path).map_err(failure)
}

/// One file as the reader lists attachments: `{id, name, mime_type, size,
/// state}`.
pub(crate) fn listed(id: &str, part: &MessagePart<'_>) -> Value {
    json!({
        "id": id,
        "name": attached::name(part),
        "mime_type": attached::mime_type(part),
        "size": part.contents().len(),
        "state": "available",
    })
}

impl Store {
    /// Plans reading the attached email `id`, an attachment id or one inside
    /// another attached email. Marks nothing read.
    pub fn attached_message_begin(&self, account: &str, params: &Value) -> Result<AttachmentPlan> {
        crate::fields(params, &["id"])?;
        self.attachment_begin(account, params)
    }
}

/// Parses an attached email, or says why it can't be shown.
pub(crate) fn parse(bytes: &[u8]) -> Result<Message<'_>> {
    attached::parse(bytes).map_err(failure)
}

/// Reads and describes the planned email off the writer; see [`describe`].
pub fn read(plan: AttachmentPlan, cancel: &CancellationToken) -> Result<Value> {
    if cancel.is_cancelled() {
        return Err(err("cancelled", "Message read cancelled"));
    }
    let (account, id) = plan.identity();
    let file = plan.open()?.file;
    describe(&account, &id, &file.name, &file.mime_type, &file.bytes)
}

/// The attached email in `bytes` for a reader: `subject`, `sender_name`,
/// `sender_email`, `sent_at`, `metadata` (To, Cc, Bcc, Reply to), `body_text`
/// with its whole history, `has_html`, `encrypted`, and `attachments` with
/// ids that open the same way. `source_version` is the SHA-256 of the bytes,
/// which `message_html` and `message_image` ask for. The text is cut at 256
/// KiB, and further if the reply would not fit, with `text_truncated` set.
pub fn describe(
    account: &str,
    id: &str,
    name: &str,
    mime_type: &str,
    bytes: &[u8],
) -> Result<Value> {
    if !attached::is_email(mime_type, name) {
        return Err(failure(AttachedError::NotAnEmail));
    }
    if attached::split_id(id).1.len() >= attached::MAX_LEVELS {
        return Err(failure(AttachedError::TooDeep));
    }
    let parsed = parse(bytes)?;
    let sender = parsed.from().and_then(|list| list.first());
    let encrypted = fm_pgp::protection(&parsed) == fm_pgp::Protection::Encrypted;
    let text = if encrypted {
        String::new()
    } else {
        fm_mail::extract_parsed_incoming_text(&parsed).unwrap_or_default()
    };
    let (body_text, text_truncated) = bounded_at(&text, MAX_TEXT);
    let (attachments, attachments_truncated) = files(id, &parsed);
    let header = |value: Option<&str>, limit| bounded_at(value.unwrap_or("").trim(), limit).0;
    let mut result = json!({
        "account": account,
        "id": id,
        "name": name,
        "size": bytes.len(),
        "source_version": format!("{:x}", HexDisplay(&Sha256::digest(bytes))),
        "subject": header(parsed.subject(), 4096),
        "sender_name": header(sender.and_then(|s| s.name()), 320),
        "sender_email": header(sender.and_then(|s| s.address()), 320),
        "sent_at": parsed.date()
            .and_then(|date| chrono::DateTime::from_timestamp(date.to_timestamp(), 0))
            .map(|date| date.to_rfc3339_opts(chrono::SecondsFormat::Secs, true)),
        "metadata": address_rows(&parsed),
        "encrypted": encrypted,
        "has_html": !encrypted && fm_mail::html_view::html_part(&parsed)
            .is_some_and(|html| !html.trim().is_empty()),
        "body_text": body_text,
        "text_truncated": text_truncated,
        "attachments": attachments,
        "attachments_truncated": attachments_truncated,
    });
    fit_reply(&mut result)?;
    Ok(result)
}

/// The files an attached email lists, by the same rules as a message's own,
/// and whether some were left out.
fn files(id: &str, parsed: &Message<'_>) -> (Vec<Value>, bool) {
    let inline = fm_mail::html_view::inline_content_ids(parsed);
    let mut files = parsed
        .attachments()
        .enumerate()
        .filter(|(_, part)| {
            !fm_mail::html_view::part_content_id(part).is_some_and(|id| inline.contains(&id))
                && !fm_pgp::is_protection_part(parsed, part)
        })
        .map(|(index, part)| listed(&attached::nested_id(id, index), part));
    let listed: Vec<Value> = files
        .by_ref()
        .take(crate::google_store::MAX_RECEIVED_ATTACHMENTS)
        .collect();
    let more = files.next().is_some();
    (listed, more)
}

#[cfg(test)]
mod tests;
