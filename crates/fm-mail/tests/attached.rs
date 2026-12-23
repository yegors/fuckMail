//! Emails attached to emails: hostile nesting, names, ids and the way down.
use fm_mail::attached::{self, AttachedError, AttachedFile, MAX_LEVELS};
use mail_parser::{MessageParser, PartType};

/// An email with `headers` holding `parts`, each a whole MIME part.
fn email(subject: &str, boundary: &str, parts: &[String]) -> String {
    let mut out = format!(
        "From: Ann <ann@example.test>\r\nSubject: {subject}\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary={boundary}\r\n\r\n--{boundary}\r\nContent-Type: text/plain\r\n\r\nBody of {subject}\r\n"
    );
    for part in parts {
        out += &format!("--{boundary}\r\n{part}\r\n");
    }
    out + &format!("--{boundary}--\r\n")
}

fn attach(inner: &str) -> String {
    format!("Content-Type: message/rfc822\r\nContent-Disposition: attachment\r\n\r\n{inner}")
}

fn file(name: &str, mime_type: &str, bytes: &[u8]) -> AttachedFile {
    AttachedFile {
        name: name.into(),
        mime_type: mime_type.into(),
        bytes: bytes.to_vec(),
    }
}

fn levels(message: &mail_parser::Message<'_>) -> usize {
    message
        .parts
        .iter()
        .filter_map(|part| match &part.body {
            PartType::Message(inner) => Some(1 + levels(inner)),
            _ => None,
        })
        .max()
        .unwrap_or(0)
}

#[test]
fn a_very_deep_email_parses_and_drops_on_a_small_stack() {
    let mut raw = "Content-Type: message/rfc822\r\n\r\n".repeat(200_000);
    raw += "Subject: bottom\r\n\r\nend\r\n";
    std::thread::Builder::new()
        .stack_size(512 * 1024)
        .spawn(move || {
            let parsed = MessageParser::default().parse(raw.as_bytes()).unwrap();
            assert!(levels(&parsed) <= 4);
            drop(parsed);
        })
        .unwrap()
        .join()
        .unwrap();
}

#[test]
fn emails_inside_an_encoded_email_are_not_copied_again() {
    // Quoted-printable text without `=` encodes to itself.
    let mut inner = "Content-Type: message/rfc822\r\n\r\n".repeat(1_000);
    inner += &format!("Subject: bottom\r\n\r\n{}\r\n", "x".repeat(100_000));
    let raw = format!(
        "Subject: outer\r\nContent-Type: message/rfc822\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n{inner}"
    );
    let parsed = MessageParser::default().parse(raw.as_bytes()).unwrap();
    fn held(message: &mail_parser::Message<'_>) -> usize {
        message.raw_message.len()
            + message
                .parts
                .iter()
                .map(|part| match &part.body {
                    PartType::Message(inner) => held(inner),
                    _ => part.contents().len(),
                })
                .sum::<usize>()
    }
    assert!(
        held(&parsed) < raw.len() * 8,
        "{} bytes held for a {} byte email",
        held(&parsed),
        raw.len()
    );
}

#[test]
fn an_email_past_the_parsed_levels_keeps_its_place_and_bytes() {
    let mut inner = email("level 6", "b6", &[]);
    for level in (0..6).rev() {
        inner = email(
            &format!("level {level}"),
            &format!("b{level}"),
            &[attach(&inner)],
        );
    }
    let outer = file("outer.eml", "message/rfc822", inner.as_bytes());
    let found = attached::descend(outer, &[0; 6]).unwrap();
    assert_eq!(
        attached::parse(&found.bytes).unwrap().subject(),
        Some("level 6")
    );
}

#[test]
fn ids_lead_down_through_attached_emails() {
    assert_eq!(attached::split_id("plain-id"), ("plain-id", vec![]));
    assert_eq!(attached::split_id("a/2/0"), ("a", vec![2, 0]));
    assert_eq!(attached::split_id("a/b/3"), ("a/b", vec![3]));
    // Not places: a sign, letters, nothing, or a number too long to be one.
    for id in ["a/+1", "a/x", "a/", "/1", "a/123456"] {
        assert_eq!(attached::split_id(id), (id, vec![]), "{id}");
    }
    let id = attached::nested_id(&attached::nested_id("pgp:m:0:9:ff", 4), 1);
    assert_eq!(attached::split_id(&id), ("pgp:m:0:9:ff", vec![4, 1]));
}

#[test]
fn files_are_found_through_every_encoding() {
    let pdf = "Content-Type: application/pdf; name=plan.pdf\r\nContent-Disposition: attachment; filename=plan.pdf\r\n\r\n%PDF inner".to_owned();
    let inner = email("Inner", "in", &[pdf]);
    let encoded = base64(inner.as_bytes());
    let outer = email(
        "Outer",
        "out",
        &[
            attach(&inner),
            format!("Content-Type: application/octet-stream; name=\"saved.EML\"\r\nContent-Disposition: attachment; filename=\"saved.EML\"\r\nContent-Transfer-Encoding: base64\r\n\r\n{encoded}"),
            format!("Content-Type: message/rfc822\r\nContent-Transfer-Encoding: base64\r\n\r\n{encoded}"),
        ],
    );
    for index in 0..3 {
        let outer = file("o.eml", "message/rfc822", outer.as_bytes());
        let found = attached::descend(outer, &[index, 0]).unwrap();
        assert_eq!(found.name, "plan.pdf", "{index}");
        assert_eq!(found.mime_type, "application/pdf");
        assert_eq!(found.bytes.trim_ascii_end(), b"%PDF inner");
    }
}

fn base64(bytes: &[u8]) -> String {
    const SET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::new();
    for chunk in bytes.chunks(3) {
        let n = chunk
            .iter()
            .chain([0u8; 3].iter())
            .take(3)
            .fold(0u32, |n, b| n << 8 | u32::from(*b));
        for i in 0..4 {
            out.push(if i <= chunk.len() {
                SET[(n >> (18 - 6 * i) & 63) as usize] as char
            } else {
                '='
            });
        }
    }
    out
}

#[test]
fn missing_deep_and_foreign_files_are_refused() {
    let raw = email("Only text", "b", &[]);
    let open = |name: &str, mime: &str, path: &[usize]| {
        attached::descend(file(name, mime, raw.as_bytes()), path).map(|f| f.name)
    };
    assert_eq!(
        open("a.eml", "message/rfc822", &[0]),
        Err(AttachedError::NotFound)
    );
    assert_eq!(
        open("a.pdf", "application/pdf", &[0]),
        Err(AttachedError::NotAnEmail)
    );
    assert_eq!(
        open("a.eml", "message/rfc822", &[0; MAX_LEVELS + 1]),
        Err(AttachedError::TooDeep)
    );
    for other in [
        &b""[..],
        b"%PDF-1.7\nnot an email",
        b"\0\x01\x02",
        b"plain words",
    ] {
        assert_eq!(
            attached::parse(other).map(|_| ()),
            Err(AttachedError::NotAnEmail),
            "{other:?}"
        );
    }
}

#[test]
fn names_can_not_hide_what_a_file_is() {
    let parts = [
        "Content-Type: application/octet-stream\r\nContent-Disposition: attachment; filename*=UTF-8''invoice%E2%80%AEfdp.exe\r\n\r\nx".to_owned(),
        "Content-Type: application/octet-stream\r\nContent-Disposition: attachment; filename*=UTF-8''a%0D%0Ab%00.txt\r\n\r\nx".to_owned(),
        "Content-Type: application/octet-stream\r\nContent-Disposition: attachment\r\n\r\nx".to_owned(),
        attach("Subject: Trip a/b\r\n\r\nx"),
        attach("From: a@example.test\r\n\r\nx"),
    ];
    let raw = email("Names", "b", &parts);
    let parsed = MessageParser::default().parse(raw.as_bytes()).unwrap();
    let names: Vec<String> = parsed.attachments().map(attached::name).collect();
    assert_eq!(
        names,
        [
            "invoicefdp.exe",
            "ab.txt",
            "attachment.bin",
            "Trip a-b.eml",
            "Attached email.eml"
        ]
    );
}

#[test]
fn an_email_is_known_by_type_or_name() {
    assert!(attached::is_email("message/rfc822", "x"));
    assert!(attached::is_email("Message/Global", ""));
    assert!(attached::is_email("application/octet-stream", "note.EML"));
    assert!(!attached::is_email("text/plain", "eml"));
    assert!(!attached::is_email("application/pdf", "a.eml.pdf"));
}
