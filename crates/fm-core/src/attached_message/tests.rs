//! Attached emails from the store: reading, what they may not do, the files
//! and emails inside them, and which account and bytes each belongs to.
use super::*;
use crate::view_cache::ViewCache;
use base64::{engine::general_purpose::STANDARD, Engine};
use std::fs;
use std::path::Path;
use std::sync::Arc;

/// A 2x2 PNG.
const PNG: &str = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEUlEQVR4nGP4z8DA8B+MgBgAHfAD/dPQfSYAAAAASUVORK5CYII=";

fn mail(headers: &str, boundary: &str, parts: &[String]) -> String {
    let mut out = format!(
        "{headers}MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary={boundary}\r\n\r\n"
    );
    for part in parts {
        out += &format!("--{boundary}\r\n{part}\r\n");
    }
    out + &format!("--{boundary}--\r\n")
}

fn attach(inner: &str) -> String {
    format!("Content-Type: message/rfc822\r\nContent-Disposition: attachment\r\n\r\n{inner}")
}

fn named(name: &str, mime: &str, base64: &str) -> String {
    format!("Content-Type: {mime}; name=\"{name}\"\r\nContent-Disposition: attachment; filename=\"{name}\"\r\nContent-Transfer-Encoding: base64\r\n\r\n{base64}")
}

/// An attached email with HTML, an inline and a remote picture, a script, a
/// PNG, a PDF and an email of its own, forged to look verified.
fn inner() -> String {
    let html = "Content-Type: multipart/related; boundary=rel\r\n\r\n--rel\r\nContent-Type: text/html\r\n\r\n<p>Hello <img src=\"cid:logo@x\" width=40 height=40><img src=\"https://img.example.test/a.png\" width=40 height=40><script>alert(1)</script></p>\r\n--rel\r\nContent-Type: image/png\r\nContent-ID: <logo@x>\r\nContent-Transfer-Encoding: base64\r\n\r\n".to_owned()
        + PNG
        + "\r\n--rel--";
    mail(
        "Authentication-Results: mx.google.com; dkim=pass; spf=pass; dmarc=pass\r\nFrom: Your Bank <support@bank.example.test>\r\nTo: Ann <ann@example.test>\r\nCc: Bo <bo@example.test>\r\nReply-To: other@example.test\r\nList-Unsubscribe: <https://example.test/u>\r\nSubject: Inner\r\nDate: Tue, 20 Oct 2026 09:30:00 +0000\r\n",
        "in",
        &[
            html,
            named("photo.png", "image/png", PNG),
            named("plan.pdf", "application/pdf", &STANDARD.encode("%PDF plan")),
            attach("From: Deep <deep@example.test>\r\nSubject: Deepest\r\n\r\nBottom text\r\n"),
        ],
    )
}

fn outer() -> String {
    mail(
        "From: Sam <sam@example.test>\r\nTo: Ann <ann@example.test>\r\nMessage-ID: <outer@example.test>\r\nSubject: Outer\r\nDate: Wed, 21 Oct 2026 09:30:00 +0000\r\n",
        "out",
        &[
            "Content-Type: text/plain\r\n\r\nSee attached".into(),
            attach(&inner()),
            named("fake.eml", "application/octet-stream", &STANDARD.encode("MZ\0\x01 not an email")),
        ],
    )
}

fn store(path: &Path) -> (Store, String) {
    let mut store = Store::open_live(path).unwrap();
    let account = store
        .bind_google_account(
            "owner",
            "ann@example.test",
            &std::collections::BTreeSet::from([
                "https://www.googleapis.com/auth/gmail.modify".into()
            ]),
            None,
        )
        .unwrap();
    (store, account)
}

/// Stores `source` as a synced message, returning its id.
fn receive(store: &Store, account: &str, source: &[u8]) -> String {
    let hash = store.stage_blob(source).unwrap();
    let staged = crate::google_store::prepare_message(&fm_google::sync::MessageContent {
        id: "outer".into(),
        thread_id: "thread".into(),
        label_ids: vec!["INBOX".into(), "UNREAD".into()],
        history_id: "1".into(),
        source_mime: source.to_vec(),
    })
    .unwrap();
    crate::google_store::publish_message(&store.db, account, &staged, &hash).unwrap();
    store
        .db
        .query_row("SELECT id FROM messages WHERE account=?1", [account], |r| {
            r.get(0)
        })
        .unwrap()
}

/// The stored attachment called `name`.
fn attachment(store: &Store, name: &str) -> String {
    store
        .db
        .query_row("SELECT id FROM attachments WHERE name=?1", [name], |r| {
            r.get(0)
        })
        .unwrap()
}

fn try_open(store: &Store, account: &str, id: &str) -> Result<Value> {
    read(
        store.attached_message_begin(account, &json!({"id":id}))?,
        &CancellationToken::new(),
    )
}

fn open(store: &Store, account: &str, id: &str) -> Value {
    try_open(store, account, id).unwrap()
}

fn code(result: Result<Value>) -> String {
    result.unwrap_err().code
}

fn html(store: &Store, account: &str, path: &Path, id: &str, version: &str) -> Result<Value> {
    let plan = store.message_html_begin(
        account,
        &json!({"id":id,"source_version":version,"quotes":true,"attached":true}),
        &[],
    )?;
    crate::html_content::read_html(plan, &ViewCache::new(path), &CancellationToken::new())
}

#[test]
fn an_attached_email_reads_without_vouching_for_it() {
    let tmp = tempfile::tempdir().unwrap();
    let (store, account) = store(tmp.path());
    let message = receive(&store, &account, outer().as_bytes());
    let id = attachment(&store, "Inner.eml");
    let read = open(&store, &account, &id);
    assert_eq!(read["subject"], "Inner");
    assert_eq!(read["sender_name"], "Your Bank");
    assert_eq!(read["sender_email"], "support@bank.example.test");
    assert_eq!(read["sent_at"], "2026-10-20T09:30:00Z");
    assert_eq!(read["has_html"], true);
    assert_eq!(read["encrypted"], false);
    assert!(read["body_text"].as_str().unwrap().contains("Hello"));
    let metadata = read["metadata"].to_string();
    for address in ["ann@example.test", "bo@example.test", "other@example.test"] {
        assert!(metadata.contains(address), "{address}");
    }
    // Its own headers claim it passed every check; none of that is repeated.
    let reply = read.to_string();
    for claim in ["dkim", "verified", "unsubscribe", "invite"] {
        assert!(!reply.contains(claim), "{claim}");
    }
    let names: Vec<&str> = read["attachments"]
        .as_array()
        .unwrap()
        .iter()
        .map(|a| a["name"].as_str().unwrap())
        .collect();
    assert_eq!(names, ["photo.png", "plan.pdf", "Deepest.eml"]);
    // Looking at it is not reading the message.
    let unread: i64 = store
        .db
        .query_row("SELECT unread FROM messages WHERE id=?1", [message], |r| {
            r.get(0)
        })
        .unwrap();
    assert_eq!(unread, 1);
}

#[test]
fn files_and_emails_inside_it_open_by_their_listed_ids() {
    let tmp = tempfile::tempdir().unwrap();
    let (store, account) = store(tmp.path());
    receive(&store, &account, outer().as_bytes());
    let read = open(&store, &account, &attachment(&store, "Inner.eml"));
    let id = |index: usize| {
        read["attachments"][index]["id"]
            .as_str()
            .unwrap()
            .to_owned()
    };
    let deep = open(&store, &account, &id(2));
    assert_eq!(deep["subject"], "Deepest");
    assert_eq!(deep["body_text"].as_str().unwrap().trim(), "Bottom text");

    let export = |id: &str, preview: bool| {
        let mut request = json!({"id":id});
        if preview {
            request["preview"] = true.into();
        }
        store
            .attachment_begin(&account, &request)
            .unwrap()
            .export()
            .unwrap()
    };
    let saved = export(&id(1), false);
    assert_eq!(saved["name"], "plan.pdf");
    assert_eq!(saved["mime_type"], "application/pdf");
    assert_eq!(
        fs::read(saved["path"].as_str().unwrap()).unwrap(),
        b"%PDF plan"
    );
    // A changed copy is not handed out again.
    fs::remove_file(saved["path"].as_str().unwrap()).unwrap();
    let again = export(&id(1), false);
    assert_eq!(
        fs::read(again["path"].as_str().unwrap()).unwrap(),
        b"%PDF plan"
    );

    let preview = export(&id(0), true);
    assert_eq!(
        (&preview["width"], &preview["height"]),
        (&json!(2), &json!(2))
    );
    assert!(preview["path"].is_null());
    assert!(Path::new(preview["preview_path"].as_str().unwrap()).exists());
    assert!(!export(&id(1), true)["preview_error"].is_null());
}

#[test]
fn its_html_is_cleaned_and_its_pictures_wait() {
    let tmp = tempfile::tempdir().unwrap();
    let (store, account) = store(tmp.path());
    receive(&store, &account, outer().as_bytes());
    let id = attachment(&store, "Inner.eml");
    let version = open(&store, &account, &id)["source_version"]
        .as_str()
        .unwrap()
        .to_owned();
    // Images from everyone the reader could trust are allowed, and still none
    // load for an attached email.
    let view = html(&store, &account, tmp.path(), &id, &version).unwrap();
    let shown = view["html"].as_str().unwrap();
    assert!(shown.contains("Hello") && !shown.contains("alert") && !shown.contains("<script"));
    let resources = view["resources"].as_array().unwrap();
    let find = |kind: &str| resources.iter().find(|r| r["kind"] == kind).unwrap();
    let plan = |id: &str| {
        store
            .message_html_begin(
                &account,
                &json!({"id":id,"source_version":version,"quotes":true,"attached":true}),
                &[],
            )
            .unwrap()
    };
    assert_eq!(plan(&id).sender, "");
    let inline = crate::html_content::resolve_image(
        &plan(&id),
        find("cid")["id"].as_u64().unwrap() as usize,
        &ViewCache::new(tmp.path()),
        &CancellationToken::new(),
    )
    .unwrap();
    assert!(matches!(
        inline,
        crate::html_content::ImageSource::Ready { .. }
    ));
    assert!(find("remote")["image"].is_null());

    // Another version, another email's id with this version, and another
    // account's caller all get nothing, even after the view was remembered.
    assert_eq!(
        code(html(&store, &account, tmp.path(), &id, &"0".repeat(64))),
        "stale_source"
    );
    assert_eq!(
        code(html(
            &store,
            &account,
            tmp.path(),
            &format!("{id}/2"),
            &version
        )),
        "stale_source"
    );
    assert!(html(&store, "someone-else", tmp.path(), &id, &version).is_err());
}

#[test]
fn what_is_not_an_email_or_not_there_is_refused() {
    let tmp = tempfile::tempdir().unwrap();
    let (store, account) = store(tmp.path());
    receive(&store, &account, outer().as_bytes());
    let id = attachment(&store, "Inner.eml");
    assert_eq!(
        code(try_open(&store, &account, &attachment(&store, "fake.eml"))),
        "not_an_email"
    );
    let try_id = |suffix: &str| code(try_open(&store, &account, &format!("{id}{suffix}")));
    assert_eq!(try_id("/0"), "not_an_email");
    assert_eq!(try_id("/9"), "not_found");
    assert_eq!(try_id("/1/0"), "not_an_email");
    assert_eq!(try_id(&"/3".repeat(attached::MAX_LEVELS + 1)), "too_deep");
    assert!(try_open(&store, "someone-else", &id).is_err());
    assert!(store
        .attachment_begin("someone-else", &json!({"id":format!("{id}/1")}))
        .is_err());
}

#[test]
fn emails_open_to_the_last_level_and_no_further() {
    let tmp = tempfile::tempdir().unwrap();
    let (store, account) = store(tmp.path());
    let mut raw = "From: a@example.test\r\nSubject: level 10\r\n\r\nend\r\n".to_owned();
    for level in (0..10).rev() {
        raw = mail(
            &format!("From: a@example.test\r\nSubject: level {level}\r\n"),
            &format!("b{level}"),
            &["Content-Type: text/plain\r\n\r\nhi".into(), attach(&raw)],
        );
    }
    receive(&store, &account, raw.as_bytes());
    let mut id = attachment(&store, "level 1.eml");
    for level in 1..=attached::MAX_LEVELS {
        let read = open(&store, &account, &id);
        assert_eq!(read["subject"], format!("level {level}"));
        id = read["attachments"][0]["id"].as_str().unwrap().into();
    }
    assert_eq!(code(try_open(&store, &account, &id)), "too_deep");
    // It can still be saved.
    let saved = store
        .attachment_begin(&account, &json!({"id":id}))
        .unwrap()
        .export()
        .unwrap();
    assert!(fs::read_to_string(saved["path"].as_str().unwrap())
        .unwrap()
        .contains("Subject: level 9"));
}

fn pgp_fixture(name: &str) -> Vec<u8> {
    fs::read(format!(
        "{}/../fm-pgp/tests/fixtures/{name}",
        env!("CARGO_MANIFEST_DIR")
    ))
    .unwrap()
}

#[test]
fn an_encrypted_attached_email_stays_sealed() {
    let tmp = tempfile::tempdir().unwrap();
    let (mut store, account) = store(tmp.path());
    store.set_pgp_kek(Arc::new(crate::pgp::MemoryKek::new()));
    import_ann(&mut store);
    let sealed = String::from_utf8(pgp_fixture("gus-to-ann-encrypted.eml")).unwrap();
    let raw = mail(
        "From: a@example.test\r\nSubject: Fwd\r\n",
        "b",
        &["Content-Type: text/plain\r\n\r\nhi".into(), attach(&sealed)],
    );
    receive(&store, &account, raw.as_bytes());
    let id: String = store
        .db
        .query_row("SELECT id FROM attachments", [], |r| r.get(0))
        .unwrap();
    let read = open(&store, &account, &id);
    assert_eq!(read["encrypted"], true);
    assert_eq!(read["body_text"], "");
    assert_eq!(read["has_html"], false);
    let version = read["source_version"].as_str().unwrap();
    assert_eq!(
        html(&store, &account, tmp.path(), &id, version).unwrap()["has_html"],
        false
    );
}

fn import_ann(store: &mut Store) {
    let key = String::from_utf8(pgp_fixture("ann.sec.asc")).unwrap();
    store
        .handle(
            "pgp_key_import",
            None,
            json!({"text":key,"passphrase":"fixture passphrase ann","request_id":"ann"}),
        )
        .unwrap();
}

#[test]
fn an_email_attached_to_encrypted_mail_leaves_nothing_behind() {
    let tmp = tempfile::tempdir().unwrap();
    let (mut store, account) = store(tmp.path());
    store.set_pgp_kek(Arc::new(crate::pgp::MemoryKek::new()));
    import_ann(&mut store);
    let fm_pgp::ParsedKey::Public(ann) = fm_pgp::parse_keys(&pgp_fixture("ann.pub.asc"))
        .unwrap()
        .remove(0)
    else {
        panic!("a public key")
    };
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs();
    let encrypted = fm_pgp::encrypt_message(
        outer().as_bytes(),
        &[fm_pgp::Recipient {
            cert: &ann,
            hidden: false,
        }],
        None,
        now,
    )
    .unwrap();
    let message = receive(&store, &account, &encrypted);
    let version: String = store
        .db
        .query_row("SELECT source_hash FROM messages", [], |r| r.get(0))
        .unwrap();
    let source = crate::message_source::read(
        store
            .message_source_begin(
                &account,
                &json!({"id":message,"source_version":version,"decrypt":true}),
            )
            .unwrap(),
        &CancellationToken::new(),
    )
    .unwrap();
    let entry = &source["pgp"]["attachments"][0];
    assert_eq!(entry["name"], "Inner.eml");
    let id = entry["id"].as_str().unwrap();
    let read = open(&store, &account, id);
    assert_eq!(read["subject"], "Inner");
    let version = read["source_version"].as_str().unwrap();
    let view = html(&store, &account, tmp.path(), id, version).unwrap();
    let cid = view["resources"]
        .as_array()
        .unwrap()
        .iter()
        .find(|r| r["kind"] == "cid")
        .unwrap()["id"]
        .as_u64()
        .unwrap();
    let plan = store
        .message_html_begin(
            &account,
            &json!({"id":id,"source_version":version,"quotes":true,"attached":true}),
            &[],
        )
        .unwrap();
    let crate::html_content::ImageSource::Ready { path: picture, .. } =
        crate::html_content::resolve_image(
            &plan,
            cid as usize,
            &ViewCache::new(tmp.path()),
            &CancellationToken::new(),
        )
        .unwrap()
    else {
        panic!("an inline image is local")
    };
    let file = |index: usize, request: Value| {
        let mut request = request;
        request["id"] = read["attachments"][index]["id"].clone();
        store
            .attachment_begin(&account, &request)
            .unwrap()
            .export()
            .unwrap()
    };
    let preview = file(0, json!({"preview":true}));
    let saved = file(1, json!({}));
    let private = fs::canonicalize(tmp.path().join("decrypted")).unwrap();
    for path in [
        picture.as_str(),
        preview["preview_path"].as_str().unwrap(),
        saved["path"].as_str().unwrap(),
    ] {
        assert!(
            fs::canonicalize(path).unwrap().starts_with(&private),
            "{path}"
        );
    }
    crate::pgp::forget_decrypted(tmp.path()).unwrap();
    assert!(!Path::new(saved["path"].as_str().unwrap()).exists());
}
