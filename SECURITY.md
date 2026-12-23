# Security policy

## Reporting a vulnerability

Please report security problems privately, using GitHub's **Report a vulnerability**
button on this repository's Security tab. Don't open a public issue. Include what you
found, how to reproduce it, and which platform and commit you tested. There are no
releases yet, so fixes land on `main`.

## What fuckMail stores and where

- **Credentials.** Google access and refresh tokens, and the optional image-proxy password,
  live in the operating system's credential store (Windows Credential Manager, the macOS
  Keychain, or the Secret Service on Linux), not in the profile folder.
- **Mail and calendar data.** Messages, original MIME sources, attachments and calendar
  events are stored in an SQLite database and files in the profile folder:
  - `%LOCALAPPDATA%\fuckMail\default\` on Windows;
  - `~/Library/Application Support/fuckMail/default/` on macOS;
  - `$XDG_DATA_HOME/fuckMail/default/` (usually `~/.local/share/fuckMail/default/`) on Linux.

  The demo profile lives beside it in `demo-v1/`.

  **The app does not encrypt this data.** It refuses profile folders owned by or shared with
  other users, but beyond that it relies on your OS account and full-disk encryption (BitLocker,
  FileVault or LUKS). Keep the profile out of cloud-synced folders.

  OpenPGP-encrypted mail is the exception: it is stored as received and decrypted only in
  memory while you read it, so its text never reaches the database, search or local models.
  Its pictures and any attachment you open or preview are written to a `decrypted` folder in
  the profile, which the engine empties when it starts and stops; a copy you save elsewhere is
  yours to look after.
- **OpenPGP keys.** Public keys and sealed secret keys are stored in the profile's database.
  Each secret key is sealed with AES-256-GCM under a key kept in the OS credential store (one
  entry per profile), so the database alone can't open it; without that entry, secret keys
  can't be used, and the app never falls back to storing them in the clear. A passphrase on an
  imported key is removed once it is sealed. Exported secret keys are always protected with a
  passphrase of at least 12 characters. The engine writes every exported key to a file only
  your OS account can read, on every platform (an owner-only access list on Windows, mode 0600
  elsewhere). Keys never leave the machine except as files you export: there are no keyserver
  or key-discovery lookups. A key attached to mail is shown, with its fingerprint, before it is
  imported, and only public keys import from mail.
- **Google app registration.** A build's OAuth client file (`google-oauth-client.json`)
  identifies the app, not a user, and contains no tokens. See
  [Google sign-in setup](docs/build-development.md#google-sign-in-setup).

## Network access

fuckMail has no servers of its own and sends no telemetry. The engine connects to:

- Google's OAuth, Gmail and Calendar APIs, for the accounts you connect;
- remote images in a message, over HTTPS only, and only after you choose to load them.
  They can go through an HTTPS proxy you configure;
- sender pictures (on by default; turn off in Settings → Mail):
  - Google's public site-icon service, with the root domain of automated senders;
  - Gravatar, with a SHA-256 hash of a person's address, for their public profile photo;
- a mailing list's one-click unsubscribe URL, only when you choose Unsubscribe (mailto
  unsubscribes are sent through Gmail, only after you confirm the address, subject and
  text, and only to the verified sender's own domain);
- `www.gstatic.com/generate_204`, only when you test an image proxy you configured;
- a local model server such as Ollama, only if you enable local AI. It must be on this
  machine (`localhost` with an explicit port).

## Local attack surface

- The GUI and the `fm` CLI talk to the engine over a named pipe (Windows) or a Unix socket.
  Only the same OS user can connect: on Windows through the pipe's access list, on
  macOS and Linux through socket permissions and a peer-credential check. Every program
  running as you is trusted alike: it could also read the profile folder. So keeping
  encrypted mail sealed until you click **Decrypt**, and the backup passphrase rules, are
  how the app behaves, not a barrier against other programs: one running as you can ask the
  engine to decrypt mail or export a secret key under a passphrase it chooses. On macOS that
  skips the keychain's per-app prompt, since the engine already holds the key that seals
  your secret keys.
- Received HTML is rebuilt by the engine's sanitizer, which drops scripts and
  trackers, before the GUI renders it with litehtml. litehtml has no scripting or
  networking. HTML built to be slow to parse is shown as plain text, and a layout that
  takes more than 2 seconds is stopped.
- No component listens on a network port, except during Google sign-in: a temporary
  listener on `127.0.0.1` receives the OAuth callback, then closes.
- Attachments the app opens or saves are marked as downloaded from the internet, so
  Gatekeeper (macOS) and SmartScreen and Office Protected View (Windows) check them.
  Only documents, pictures, audio, video and zip files open from the app, judged by both
  the sender's file name and the saved copy; anything else must be saved and opened by
  you. Downloaded names lose leading dots, invisible and right-to-left characters, and
  Windows device names. Attachment previews are images the engine decoded and
  re-encoded. Videos decode only when you press Play, and only MP4, QuickTime, Matroska
  and WebM files, checked by their first bytes, reach the in-app player.
- An email attached to another is a file anyone could have written. The app shows it without
  a sender check, says so, and offers no reply, invitation or unsubscribe for it. It passes
  the same sanitizer and link checks, never loads remote images by itself, and stays sealed
  if encrypted. Emails are parsed at most four deep at once and opened at most eight deep.
- A warning shows on received mail when Gmail's SPF, DKIM or DMARC checks fail or the
  sender's name or domain looks disguised. Only Gmail's own topmost
  `Authentication-Results` header is trusted; quoted values in it can't add results,
  and conflicting results count as failures.
- `fm` replaces terminal control characters in mail and calendar text before printing it.
