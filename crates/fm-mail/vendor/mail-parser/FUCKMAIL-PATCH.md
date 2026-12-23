# Pinned mail-parser 0.11.9 with a limit on nested emails

Source: crates.io `mail-parser` 0.11.9, upstream commit `918cc0c891f5e2a0009ccab4e935e91f68c673be` of [mail-parser](https://github.com/stalwartlabs/mail-parser). `src/` and `README.md` are the registry crate's; the manifest leaves out the example, test and bench targets, whose files are not kept. This copy uses the upstream MIT licensing option (`LICENSE-MIT`). The root `Cargo.toml` puts it in place of the registry crate for every crate in the workspace.

The patch is in `src/parsers/message.rs`; each change is marked `fuckMail patch`. Upstream parses an email attached to an email (`message/rfc822`) as part of the outer one, however deep the nesting goes:

- Dropping the result recurses once per level. About 100,000 levels, a 3 MB message, overflow a 2 MB worker stack and abort the engine, on every sync that meets the message.
- Upstream counts levels only for base64 and quoted-printable emails (3). Inside one of those, every nested email is copied with all of the decoded bytes around it. A 1 MB message with 1,000 nested emails took over 1 GB.

Now at most `MAX_NESTED` (4) levels are parsed, whatever their encoding, and emails inside an encoded one are not parsed. An email past the limit is an ordinary attachment in the same place in the list, with its own bytes, so a caller can parse it by itself. `fm_mail::attached` opens nested emails that way, one level at a time.

The regressions in `../../tests/attached.rs` drop 200,000 nested levels on a small stack and bound the copies of an encoded chain. Keep them when replacing this copy.

Upstream 1.0 is a rewrite that needs a newer Rust than this workspace's minimum and has a different API. It records a nesting limit, so moving to it should make this copy unnecessary; that has not been checked. No upstream issue or pull request has been submitted.
