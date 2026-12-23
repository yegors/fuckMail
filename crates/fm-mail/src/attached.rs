//! Emails attached to emails: `message/rfc822` parts and `.eml` files. Says
//! which files are emails, what one without a name is called, and finds a
//! file inside one, however deep, by the ids the reader lists.
//!
//! Each email is parsed by itself, one level at a time, so what an outer
//! email nests costs nothing until it is opened.
use mail_parser::{Message, MessageParser, MessagePart, MimeHeaders, PartType};

/// Most emails opened one inside another. Files at the last level can still
/// be saved, but an email there is not opened.
pub const MAX_LEVELS: usize = 8;

/// Longest name given to a file, in characters.
const MAX_NAME_CHARS: usize = 255;
/// Longest subject used as a file name, in characters.
const MAX_SUBJECT_CHARS: usize = 100;

/// Why a file inside an attached email could not be read.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AttachedError {
    /// The file is not an email, or has none of an email's headers.
    NotAnEmail,
    /// The email holds no file at that place.
    NotFound,
    /// More than [`MAX_LEVELS`] emails inside one another.
    TooDeep,
}

/// A file taken out of an email.
pub struct AttachedFile {
    pub name: String,
    pub mime_type: String,
    pub bytes: Vec<u8>,
}

/// Whether a file reads as an email, from its type or its `.eml` name.
pub fn is_email(mime_type: &str, name: &str) -> bool {
    let mime_type = mime_type.trim();
    mime_type.eq_ignore_ascii_case("message/rfc822")
        || mime_type.eq_ignore_ascii_case("message/global")
        || name
            .trim_end()
            .rsplit_once('.')
            .is_some_and(|(_, extension)| extension.eq_ignore_ascii_case("eml"))
}

/// The id of file `index` inside the attached email `id`.
pub fn nested_id(id: &str, index: usize) -> String {
    format!("{id}/{index}")
}

/// Splits an attachment id into the message's own attachment and the place
/// of the file inside it, outermost first: `a/2/0` is the first file of the
/// third file of `a`. An ordinary id has no places.
pub fn split_id(id: &str) -> (&str, Vec<usize>) {
    let (mut base, mut path) = (id, Vec::new());
    while let Some((rest, last)) = base.rsplit_once('/') {
        let number = !rest.is_empty()
            && (1..=5).contains(&last.len())
            && last.bytes().all(|b| b.is_ascii_digit());
        let Some(index) = number.then(|| last.parse().ok()).flatten() else {
            break;
        };
        path.push(index);
        base = rest;
    }
    path.reverse();
    (base, path)
}

/// Parses an attached email. Bytes with none of the headers every email
/// carries are some other file with an email's name or type.
pub fn parse(bytes: &[u8]) -> Result<Message<'_>, AttachedError> {
    MessageParser::default()
        .parse(bytes)
        .filter(|m| {
            m.from().is_some() || m.to().is_some() || m.subject().is_some() || m.date().is_some()
        })
        .ok_or(AttachedError::NotAnEmail)
}

/// Follows `path` from `file` down through the emails inside it.
pub fn descend(mut file: AttachedFile, path: &[usize]) -> Result<AttachedFile, AttachedError> {
    if path.len() > MAX_LEVELS {
        return Err(AttachedError::TooDeep);
    }
    for index in path {
        if !is_email(&file.mime_type, &file.name) {
            return Err(AttachedError::NotAnEmail);
        }
        let next = {
            let message = parse(&file.bytes)?;
            let part = message
                .attachments()
                .nth(*index)
                .ok_or(AttachedError::NotFound)?;
            take(part)
        };
        file = next;
    }
    Ok(file)
}

/// A part as a file of its own.
pub fn take(part: &MessagePart<'_>) -> AttachedFile {
    AttachedFile {
        name: name(part),
        mime_type: mime_type(part),
        bytes: part.contents().to_vec(),
    }
}

/// A part's name for a list: the sender's, without control characters or the
/// direction overrides that can make `exe.pdf` of `fdp.exe`, else
/// [`fallback_name`].
pub fn name(part: &MessagePart<'_>) -> String {
    let given: String = part
        .attachment_name()
        .unwrap_or_default()
        .chars()
        .filter(|c| !hidden(*c))
        .take(MAX_NAME_CHARS)
        .collect();
    if given.trim().is_empty() {
        fallback_name(part)
    } else {
        given
    }
}

/// The name of a part its sender gave none: an email's subject, as mail apps
/// name one they save, or a general name.
pub fn fallback_name(part: &MessagePart<'_>) -> String {
    let is_message = matches!(part.body, PartType::Message(_));
    if !is_message && !is_email(&mime_type(part), "") {
        return "attachment.bin".into();
    }
    let subject: String = part
        .message()
        .and_then(|message| message.subject())
        .unwrap_or_default()
        .chars()
        .filter(|c| !hidden(*c))
        .map(|c| if matches!(c, '/' | '\\') { '-' } else { c })
        .take(MAX_SUBJECT_CHARS)
        .collect();
    let subject = subject.trim();
    if subject.is_empty() {
        "Attached email.eml".into()
    } else {
        format!("{subject}.eml")
    }
}

/// A part's declared type, `application/octet-stream` when it has none.
pub fn mime_type(part: &MessagePart<'_>) -> String {
    part.content_type()
        .map(|ct| {
            format!(
                "{}/{}",
                ct.c_type,
                ct.c_subtype.as_deref().unwrap_or("octet-stream")
            )
        })
        .unwrap_or_else(|| "application/octet-stream".into())
}

/// Control characters, and the ones that reorder the text around them.
fn hidden(c: char) -> bool {
    c.is_control()
        || matches!(c, '\u{200e}' | '\u{200f}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}')
}
