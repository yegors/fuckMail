# Changelog

Notable changes to fuckMail. There are no tagged releases yet; everything is unreleased.

## 2026-12-23

- Emails attached to an email (`.eml` files and forwarded originals) open in the app: subject, people, date, text or HTML, and their attachments. Emails inside those open the same way; `Esc` goes back one.
- An attached email says its sender and date can't be checked, always shows the full address and never loads remote images by itself. Encrypted ones can be downloaded, not read.
- An attached email without a file name is listed by its subject.
- `fm attachment ID --read` and `fm google attachment ID --read` print an attached email and the ids of the files in it.
- A message with thousands of emails nested inside one another can no longer crash the engine or use gigabytes of memory.
- Security updates to the libraries behind the mail database, OpenPGP, Google sign-in and HTML cleaning. Existing profiles and keys work as before.
- Building now needs Rust 1.89; run `bootstrap` again to get it.

## 2026-12-22

- Calendar's Month view scrolls by week: turn the mouse wheel, swipe on a trackpad, or press `↑` / `↓`. The title follows the month filling the middle of the grid, and the first of each month shows its name.
- A **Today** / **This week** / **This month** button sits beside the date control in every Calendar view. It turns the accent colour once you've moved away. `T` does the same, and brings the current time into view if you're already there.
- Pointing at a day in Month shows a **+** that starts an event on that day.
- Drag an event to move it: to another time or day in Day and Week, or to another day in Month and Week's all-day row. Drag the foot of an event to change its length. `Esc` puts it back, and Undo is offered before anything is sent to Google.
- A dragged event with guests asks first, since Google emails them. A repeating one asks which occurrences to change; moving to another day applies to that occurrence only.
- The wheel turns the pages of Calendar's date picker, and picking the current month there opens on today.
- `T`, or picking another day in the week or month already shown, no longer slides the view as if it had moved.
- Mail counts stay on Calendar's days while the next dates load.
- Any event on a calendar you can write to can be deleted, not only ones you organized: invitations, events Gmail made and locked events too. The confirmation says when only your copy goes. `Delete` works on an open event.
- **Yes**, **Maybe** and **No** now work on invitations they used to refuse: locked events, meetings from other video services, and an invitation to a single day of a repeating event.
- Closing the event editor with `Esc` or ✕ asks before discarding what you've typed. It used to drop it.
- An event you can't change right now says why: read-only calendar access, or paused sync.
- An event's overlap warning no longer counts events you declined.
- The buttons under a conversation (Reply, Forward, Delay or Done) always show. In a long email they stay at the bottom of the window, and settle into place at the end.
- **Reply all** is offered when the last message is your own and has others on Cc. It was missing, so Reply left out people you had just added. Reply also answers that last message now, not the one before it.
- Security updates to the libraries that clean the HTML you write, build outgoing mail, and read web addresses and JSON.
- fuckMail and `fm` no longer report an unexpected engine process when the engine was killed and a new one is just starting; they connect to the new one.
- A link shows as clickable as soon as the pointer enters a message, not only once the pointer moves again.
- An opened reply settles within its time limit on a slow computer too, instead of following the thread for much longer.
- `scripts/dev.sh bootstrap` rebuilds its Python environment when the Python it was made with is gone.

## 2026-12-17

- A reply with numbered points ("2. OK") just above "On …, … wrote:" no longer hides those points behind "···" as if they were the quote.
- Delay and Done under a thread take the first click while the thread is still being marked read. They used to ignore clicks for that moment.

## 2026-12-09

- Unfolding a reply's quote with "···" no longer scrolls what you've written out of view.
- A reply quotes the email the way you read it: as text unless you've chosen HTML for that sender, both in the preview and in what's sent. It was always HTML.
- "Quotes Example Ops' message" instead of "Ops's".
- `fm draft create --quote-format html|text` sets a reply's quote format.

## 2026-11-26

- Replies and reply alls quote the email they answer below your words, under "On …, … wrote:", as Gmail and Outlook do, so people whose mail app has no threads can see what you're answering. fuckMail's own thread view still shows only your words.
- The composer shows the quote folded under "···" above the format bar; click to see it, or **Leave out** to send without it. Replies to encrypted mail never quote it.
- `fm draft save --quote on|off` sets the same choice from the CLI.

## 2026-11-24

- Opening a reply or forward under a long email no longer scrolls the email's start out of view. The thread stops at the top of the message being answered, and the reply floats over it as a card, pinned to the bottom of the reader.
- Scrolling a thread with a reply open keeps the reply in view: as its place scrolls away it folds its title, From and Subject and shortens to half the reader, then floats over the thread. Scrolling back down settles it into place.
- A long reply's text no longer runs under the box's scroll bar.

## 2026-11-19

- Calendar keeps syncing after an error it can't fix right away, such as the disk being briefly unavailable while the computer wakes. It used to stop for good until fuckMail restarted, so new events and invites never arrived. It now tries again on Sync or after five minutes, as mail does.
- Labels and mail actions (Done, read, label changes) recover the same way. Labels try again on Sync or at their next ten-minute refresh, and mail actions on Sync or after five minutes, instead of stopping until fuckMail restarts.

## 2026-11-12

- Mail read on opening, Done and Delay show at once, before the engine or Google answers. A conversation read from To review now leaves it for Done the moment the next one opens, with both counts right. In a large mailbox it used to stay until a list refresh finished, and reading on kept restarting that refresh, so several moved together later.
- A list refresh asked for while one is running follows it; it no longer restarts it.
- Refreshing a long list in a large mailbox is quicker: the engine keeps the order of the lists being shown.
- When the local model's server isn't running, the queue asks again after 30 seconds, then less often, up to every 5 minutes. It used to log a failure twice a minute.

## 2026-11-11

- Search: a slash between words finds mail with all of them, in any order, in the subject or text: `notion / invoice`. Words typed together still match side by side. The search dropdown lists it under **Narrow it down**.
- Search results whose subject matches come first, within each section of the list.

## 2026-11-10

- **Reply all** is the first, filled button under a thread whenever others are on it. It could be missing until a reply had been started, leaving only the … menu.
- A search in force shows a gold strip over the list: what is searched, the words, how many matched, and **Clear**. The search box is framed in gold too.
- Clearing a search that the sender card's "All N with …" link started returns to the mailbox. The list used to stay on All mail, which has no tab, and reopened there.
- To review cards are a shade lighter than the canvas and Delayed cards have a faint gold wash, so both stand apart from Done mail.

## 2026-11-04

- Security updates for HTML sanitising (ammonia) and TLS (rustls, rustls-webpki), and a tokio fix.

## 2026-11-03

- The mail list no longer draws old conversations over new ones after it refreshes. A refresh soon after opening the app could leave cards for mail that had left To review, with the right cards pushed down and overlapping them, until you switched away and back.

## 2026-10-30

- Inbox sections sit closer together: folded months are 52 px apart again, as before cards, and a section title sits just above its first card. The scrollbar still keeps its size as months fold and open. Cards are a pixel or two further apart.

## 2026-10-28

- Inbox conversations are framed cards. A card's first label, message count and attachments sit in its top edge, with the time on the right after an amber dot while unread. Unread cards have a brighter frame and bolder sender and subject, and the open one is framed in amber. Sent, Drafts, Spam and Trash keep their rows.
- The list's folder tabs, counts, label filters and section titles are set in monospace capitals. The chosen folder is underlined in amber, and the label filters sit on a line across the list.
- An empty To review or Delayed takes one row, its title with a single line under it, and section titles sit evenly between cards. When the last conversation leaves To review, the sections below now slide up rather than staying put.
- Switching accounts, folders, searches, labels or People/Automated always starts the list at its top. It could reopen where that list was last scrolled, so older mail looked as if it were still waiting in To review.

## 2026-10-24

- Each account has its own **From name**, the name people see when you write to them, in Settings → Accounts → Edit account and `fm account-update --from-name`. It starts as the name you set in Gmail. The display name is now only what fuckMail shows, and an account whose display name is just its address no longer sends mail under the address as a name.
- A key attached to mail now shows what it is before anything is imported: its name, address and fingerprint, a warning if it isn't the sender's, and a warning if it would replace the key you already have for an address. Only public keys import from mail.
- Importing a key that claims an address another key already has, or one of your own, now asks first, in Settings and in `fm pgp import` (`--preview`, `--replace`).
- Signed and encrypted mail shows only the part that was actually signed or encrypted, and says when there was more around it.
- A warning shows when a signed message's subject, sender or recipients were changed after it was sent, or when a signed message meant for someone else was passed on to you.
- Files inside signed mail are listed again; some were hidden as if they were the signature.
- **Encrypt** no longer turns itself off when a recipient has no key: sending waits until you import their key or turn Encrypt off yourself. Replying to encrypted mail without encryption shows a warning.
- Key backups and exports are now readable only by you on Windows too, and are harder to crack if the file is stolen.

## 2026-10-23

- Encrypted mail opens sealed, its text behind redaction bars, until you click **Decrypt**. Mail you sent encrypted has **Reveal**. It stays readable until fuckMail closes or you click **Hide**, and a message without a key here says which key it needs.
- Encrypted mail sent between Gmail mailboxes now opens as written. Gmail rewrites it on delivery, and the reader showed its raw MIME instead.
- OpenPGP attachments (public keys, signatures, encrypted files) have their own card, and a public key imports with a click.
- **Encrypt** is dimmed until every recipient has a key, and hovering it says who is missing one. Encrypt by default turns on only when every recipient has a key, and Sign and Encrypt defaults now apply to the reply box under a conversation too.
- Settings → Encryption: the Sign and Encrypt switches change at once, without the page reloading around them.

## 2026-10-22

- OpenPGP: sign and encrypt mail with your own keys. **Settings → Encryption** creates keys (Ed25519 by default, or RSA 4096), imports keys from GnuPG and other apps, and backs up, exports, renews or revokes them. Pick each account's key and whether new mail signs or encrypts by default there.
- The Accounts page shows which accounts have OpenPGP on, with the key and its defaults.
- The composer has Sign and Encrypt buttons for accounts with a key, and names any recipient whose key you don't have. Encrypted mail is also encrypted to you, so your Sent copy stays readable, and its drafts stay on this computer instead of Gmail Drafts.
- Encrypted mail you receive opens decrypted, attachments included, and signed mail shows whether the signature is good and really from the sender. Its text is never stored decrypted or made searchable, and pictures or attachments you open from it are cleared when fuckMail closes.
- Secret keys are sealed with a key kept in your system keychain. Back them up from Settings → Encryption: a copy of the profile on another computer can't open them.
- `fm pgp` lists, creates, imports, exports, renews and deletes keys, sets an account's key, and checks recipients; `fm draft save --sign/--encrypt` turns protection on or off for a draft.
- Forwarding a message you read as HTML sends it as received, layout and images included, below what you write. The message area shows it under your words, read-only. Messages you read as text still forward as quoted text.
- Hover a recipient in To, Cc or Bcc to see their contact card, with their address, as you can for names in the reader. Click to open it at once.
- A forward opens at its top with two empty lines above the forwarded message, even without a signature, so you can start typing straight away.

## 2026-10-21

- The mail list shows today's conversations under Today, above the rest of This Week.

- A booby-trapped email can no longer crash or stall the engine: HTML built to be slow to parse is shown as plain text, and the reader stops any layout that takes more than 2 seconds, including after a resize or an image loads.
- Huge background images, hundreds of floating boxes and runaway font sizes in HTML mail no longer freeze the reader or use gigabytes of memory.
- A calendar invite with a hostile repeat rule can no longer freeze the app, and a flood of invites can't push your own recurring meetings off crowded day, week or month views. Repeats more often than daily, including several times of day, show as unsupported.
- Unsubscribe never sends an email without asking. When a list refuses one-click unsubscribe and offers an email instead, fuckMail shows the address, subject and text first.
- An unsubscribe email can only go to the verified sender's own domain; at Gmail, Outlook and other shared providers, only to the sender's own address. Some newsletters now offer their web page instead.
- A forged result hidden in a message's headers can no longer make a spoofed sender look verified, and a message that fails DMARC is never treated as verified.
- Only documents, pictures, audio, video and zip files open from fuckMail. Anything else, including unknown types, files without an extension and macro-enabled Office files, must be saved and opened yourself.
- Downloaded attachments get a clean name: no hidden leading dot, no invisible or right-to-left characters, no Windows device names. If Downloads is set to your home folder, they go to `~/Downloads`.
- Videos are checked by their first bytes and decode only when you press Play. Only MP4, QuickTime, Matroska and WebM play in the viewer; other videos open in your system player.
- `fm` replaces terminal control characters in mail and calendar text, so a message can't rewrite your terminal or clipboard.
- Linux notifications show a subject's tags as text instead of rendering them.

## 2026-10-16

- A subject pasted with a line break or tab no longer fails to save with "Subject must be one line". Line breaks and tabs become a single space, as the field already showed.
- Replying to or forwarding an email whose subject contains a line break no longer fails.

## 2026-10-14

- A warning sign appears left of TEXT/HTML when Gmail couldn't verify who sent a message, or the sender's name or domain looks disguised. Hover it to see why.
- "Always load images" now applies only when Gmail verifies the sender, and never in Spam.
- Unsubscribing by email asks before sending, and only offers to write to an address Gmail confirmed belongs to the sender.
- Attachments you open or save are marked as downloaded from the internet, so macOS and Windows check them before they run.
- Apps, installers, scripts, shortcuts and web pages attached to mail don't open from fuckMail. Save them to Downloads and open them yourself if you trust them.
- Attachment previews are images fuckMail re-draws itself, and videos are decoded only when you play them.
- Emails with extreme styles or huge tables can no longer freeze the reader.
- In some HTML emails, text after a paragraph inside bold or a link showed in the wrong order, and boxes laid out as inline blocks broke apart. Both now show as in a browser.

## 2026-10-13

- Mac builds can be signed with a Developer ID and notarized by Apple. They open normally, without Open Anyway, and updates stop asking whether `fm-engine` can use the keychain.

## 2026-10-12

- A small "···" button under a message shows the quoted text the reader hides, in both HTML and text, so answers written inside the quote can be read. It shows only when something was hidden; click it again to hide.
- In that quoted text, lines that aren't in the earlier email (answers typed inside the quote) are highlighted.

## 2026-10-11

- Address suggestions in To, Cc and Bcc show how many emails you've sent to and received from each person, and list the people you trade the most mail with first.

## 2026-10-10

- Right-click menus open where you click again, instead of at the left edge of the window.
- Switching between Mail and Calendar slides the new view in from its side, and the tab highlight glides across with a little stretch.
- The startup screen shows just the animated wordmark, without the blinking cursor.
- The app moves now. Menus, dropdowns, pickers, dialogs and tooltips ease in and out instead of popping.
- Done, Delay and Archive fold the conversation out of its section where it was, drifting toward where it goes, before it takes its new place. Mail leaving To review on its own timer folds the same way.
- The toast rises into place. An Undo toast shows a thin line that runs out with the time left to undo.
- Clearing your inbox gets a small check animation, once, when you finish. An inbox that was already clear stays still.
- Account counts roll as they change, Sync's arrows turn while it syncs, and switches and checkboxes move with a little give.
- Calendar slides in the direction you move through days, weeks and months.
- Settings → General → Motion: System, Full or Reduced. System follows your computer's reduce-motion setting; Reduced keeps every change without the movement.

## 2026-10-09

- Mail that arrives in the thread you're reading is marked read, so the thread no longer stays in To review after you leave it.
- Mail you open from To review moves on to Done after 10 seconds, even while it stays open. Change or turn off in Settings → Mail.
- Opening a long thread with new mail scrolls straight to the first unread message instead of showing the list of older ones.
- Paste a screenshot into a reply or new message and it attaches as "Screenshot 2026-10-09 at 14.03.22.png". Copied files attach too.
- New look throughout: a darker Graphite theme, tighter type, a slimmer top bar and a list with hairlines instead of striped rows. Times read "22 min ago", "Yday 14:02" or "Thu 13:22".
- A shortcut bar along the bottom shows the keys for the current view. Hide it in Settings → General → Shortcut bar.
- Threads list every message. The ones since your last reply open, and a click anywhere on a message's header opens or closes it.
- Summarize a whole thread with your local model from the button after Reply, Forward and Delay, or with `fm assist thread`.
- "Classify thread" works again.
- The thread's subject no longer repeats its label; the label still shows in the list and the summary. Change labels from the thread's actions menu.
- The TLDR tag lines up with the first line of the summary.
- Sync no longer shows "syncing N items" forever when antivirus removed downloaded messages.
- Linking Gmail labels no longer freezes the app on a large mailbox.

## 2026-10-08

- Forward opens with the cursor in To, so you can type the address straight away. Replies still open in the body.
- Clicking back into the app syncs your accounts straight away instead of waiting for the next timed sync.
- Address suggestions in To, Cc and Bcc appear almost at once and narrow as you type instead of blanking. On a large mailbox its slowest step took up to 0.7 s; it now takes a few milliseconds.

## 2026-10-05

- Opening unread mail shows it read at once, and Done, Delay, Read and Unread show the moment you choose them. They no longer wait behind background calendar refreshes, and Done pressed right after opening a message is no longer ignored.
- A reply drafted in Gmail, or synced from it, now sends. Before, sending it failed with "the message identity contains characters mail cannot carry".
- Reminders for meetings with long guest lists keep Join, Snooze and Dismiss on screen; the details scroll above them.
- A reminder nobody answers stops sounding one minute after the meeting starts, instead of until it ends.
- Account counts and mail lists stay fast while many conversations change at once; on a 280,000-message mailbox they took up to 2 s each.

## 2026-10-04

- Spam arriving in a large mailbox no longer freezes the app for seconds at a time. Before, each spam message held the local store for about 6 s on a mailbox of 280,000 messages.
- A busy engine no longer disconnects the app. Before, one long sync step could leave every mailbox unable to load until the app was restarted.
- Switching to Drafts, or another folder, never shows the previous folder's conversations while its own loads.
- Turning All calendars on or off is instant in Day, Week and Month: no reload or flash. Switching mail account with it off is instant too.
- Calendar left on today, this week or this month follows the date: it moves to the new day, week or month when the date changes, including after a restart. The Mail timeline does the same when left on today.

## 2026-10-03

- Clearing the last conversation in To review no longer makes the list jump: the row fades into "Inbox zero" (or "All reviewed") in place.
- Sender names in an open message are no longer cut short by a letter or two when they fit.
- Switching between Mail and Calendar is instant. Calendar's mail counts stay in place when you come back instead of reloading.
- A message your antivirus blocks (such as phishing that Windows Defender quarantines) is skipped, and the rest of that mailbox keeps syncing. Before, the whole account stopped getting mail and Sync couldn't restart it.

## 2026-10-02

- To review and Delayed have quieter headers: the icon, the name and a small count chip, without the band, and they scroll away with the list instead of staying pinned.
- Star a contact from their card (the star at the top right). Mail from starred contacts shows an amber star by the sender's name. Starring a contact is separate from Delay and changes nothing else.
- A forward brings the message's attachments along. They show under the draft like any attachment, and you can remove some or all before sending.
- A forward you send shows in its conversation straight away, as a reply does. Before, it only appeared there once Gmail's copy synced.
- After you forward a message, Reply under the conversation answers the message again, not the person you forwarded it to.
- The "…" menu on a message now replies to or forwards that message, and offers Reply all when others were on it.
- A message opened just as a draft starts no longer loses its To and Cc lines.
- The subject at the top of an open message is smaller (21px), with a little more space between lines.
- You can select and copy a message's subject, the sender's name and address, and its summary, with ⌘C or right-click → Copy.
- After the app reconnects to its local engine, Google sync starts again on its own for the accounts that were syncing. Before, they stayed paused until you clicked one.
- The local model finds the next emails to read much faster, so it holds up the rest of the app less.
- The Mail timeline no longer hides an event because the titles before it are long. A long title now ends with an ellipsis where the next event starts.
- Mail whose subject or summary contains a line break no longer draws over the rows around it in the list.
- The formatting bar under a draft is always there, so selecting text no longer makes the box jump. Bold, italic and underline also work for what you type next, and the bar shows which are on. New: bulleted and numbered lists (⌘⇧8, ⌘⇧7). Return on an empty item ends the list.

## 2026-10-01

- Long messages, such as ones with a big signature and legal notice, show all their text as you scroll. Before, parts stayed blank until you clicked.
- In search results the subject no longer has a gap under it, and Show match jumps to the first match in the message. It only appears when there's a match to go to.
- A reply stays whole in view while you write it: as it grows, Send and Discard stay on screen, and in a short window the box fits and scrolls inside. Scrolling up to re-read the thread isn't pulled back.

## 2026-09-30

- Folding and opening months keeps the mail list steady. Nothing flashes, the scrollbar always matches the list's real length, and the list is never left blank after a fold. Month labels no longer appear twice. Section headers have a little more room above them.
- Links at the end of a sentence in plain-text mail no longer include the full stop (or comma, or closing bracket), so they open the right page.
- A search opens every month that has matches, so results are never hidden in folded months. Months you fold during a search stay folded only for that search; your mailbox's own folds come back when you clear it or switch accounts.
- The app opens your local mail straight away at launch, before it contacts Google. A keychain prompt for one account no longer holds up the others or makes the app think its engine has stopped; a problem shows as the account's red dot and Retry on the Sync button.
- Replying to a Delayed thread marks it Done once Gmail accepts the reply, with the usual Undo. Turn it off in Settings → Mail → "Replying finishes Delayed mail".
- Large mailboxes no longer get stuck on "Connecting to your local mail…" shortly after launch. Local-model progress is counted beside your mail instead of in front of it, and if the local engine ever stops, the app starts it again by itself.
- Closing the window always works, even with the local engine gone. An unsaved reply asks once first.

## 2026-09-29

- The message editor checks spelling as you type, using the system spell checker on macOS and Windows. Misspelled words get a dotted red underline once you finish them; right-click one for the system's suggestions, Ignore spelling or Learn spelling. On macOS, words are corrected automatically as you type when "Correct spelling automatically" is on in System Settings, and ⌘Z brings back what you typed. Quoted and forwarded text is left alone. Linux has no spell checking yet.
- Switching mailboxes is instant: every account's current view is loaded ahead after launch, and one still loading shows nothing instead of "Inbox clear" or "Nothing open". Local-model progress no longer holds up the app while mail syncs.
- Opening a thread shows what is new: its unread messages open, or just the latest, with everything earlier folded away, including your own earlier reply. Threads no longer reopen the message you last expanded.
- Opening new mail marks it read again after a relaunch, and marking it read by hand works: background labelling no longer makes those actions fail with "State changed". An account whose saved view pointed at a removed message saves its view again.
- Settings → Accounts: each card has one ⋯ menu for Sync now, Pause or Resume syncing, Edit account and Remove account (Reconnect when disconnected). Clicking anywhere on the Labels or Signature row opens its editor.
- Done is grouped This Week, This Month, then one section per older month. This Week and This Month start open and older months start folded; each section remembers being opened or closed, and folded months cost nothing to load. Settings → Mail → "Week starts on" picks the day This Week begins.
- To review and Delayed have a solid header band that stays at the top while you scroll their mail. To review has a new icon.
- The mail list and thread scrollbars hide when idle and appear as soon as you move the pointer, scroll or point at the edge.

## 2026-09-28

- Sending a reply keeps the thread still: the message you answered stays open, the reply box turns into your sent message with a short fade, and the reader never scrolls past the end into blank space. While Gmail takes the message, a thin line sweeps along the bottom of the box.
- Forwarding a message keeps the forward in the thread it came from, as Gmail does, instead of starting a new conversation. Forwards sent before this stay where they are.
- Hiding a thread's earlier messages keeps them hidden. They no longer unfold again a few seconds later in threads where one of them had been opened.
- The reply editor keeps its cursor while a draft saves, syncs to Gmail or the thread refreshes.
- The app is called fuckMail everywhere: the macOS app, Dock and app switcher, the Windows program and the Linux binary (it was "fuckmail-gui"). The Dock shows the app's icon instead of the generic one, even for development builds, and small icons (third-party docks, lists) show it too instead of a blank tile.
- Calendar no longer shows the "Showing N of M calendars" banner; the All calendars switch shows every calendar.
- Month view no longer leaves an empty gap above the grid where Day and Week show all-day events; the weekday names sit right on top of the month.
- The account "…" menu in Settings → Accounts no longer greys out the screen behind it.
- Meeting reminders ring loudly on macOS and Linux too (they used the quiet system beep), with a clearer alarm at one minute before and at the start. Mute still silences them.
- At one minute before and at the start, a reminder you have not dismissed brings the window to the front, even from behind other windows or minimized. On macOS the Dock icon bounces if focus is refused; on Windows the taskbar button flashes.
- A reminder that appears while you type no longer snoozes, joins or closes from the keys you were already typing, and the cursor returns to where you were once it closes.

## 2026-09-27

- Changing an account's mail retention no longer re-checks mail that is already downloaded: only the newly included mail downloads. Accounts download side by side instead of taking turns. When a full re-check is still needed (after a long time offline), progress says "Checking downloaded mail" and moves, instead of looking stuck.
- Emails that are only a subject (a reminder to yourself, "lunch?") are summarized and labelled from the subject instead of failing with "no text to summarize".
- Forwarded messages read clearly in text mode: a "Forwarded message" caption, the original's From/Date/To/Subject as a compact block, its text, then the history it quotes, indented with a bar per level. HTML-only mail no longer runs lines together in text mode ("Thanks,KrisOn Thursday…"), including mail downloaded earlier; new mail is searched and previewed with the same cleaner text.

- Background updates refresh only the affected Mail areas. Progress, calendar and draft updates avoid unnecessary message preparation; updates arriving while a reader loads remain pending.

- Mail reuses cached message sources without copying them. Attachment thumbnails and the image viewer use display-sized decodes, reducing memory and repeated loading during resizing.

- Progress polling reuses unchanged mail counts, and reading or recovering saved message content avoids repeated full-file reads while keeping checksum validation.

- The Mail list/reader divider stays put when you switch accounts: one position for the whole app, remembered across restarts.
- Mail shows as plain text by default. The HTML/TEXT badge now switches just that sender to HTML (or back), and all their mail follows.
- The app reopens where you left it, at the same size, and maximized if it was. If that monitor is gone, it opens in the default place.
- Account tabs lose their pill: a thin underline in the account's colour marks the selected one and turns into a gently pulsing progress bar while an account syncs (amber downloading, silver-blue while the local model works). The ring around the letter is gone; the red disconnected dot stays.
- The account hover card shows whole numbers ("18,420 of 41,300"). Settings → Accounts keeps the short form.
- The Settings button sits in a tray like the Mail / Calendar switch.
- The composer has a title bar: Compose Email, Reply, Reply All or Forward. Starting a reply or forward scrolls the thread just enough to show the whole box, footer included.
- Draft rows no longer have a Discard link; discard from the composer, or right-click drafts in the list.
- Right-click menus on message text, the composer and text fields look like the app's other menus.
- Label chips no longer show a tooltip. The Spam / Trash menu closes when you click anywhere else or switch mailboxes.
- Acting on selected conversations no longer leaves an "N of N saved locally" line; only a problem shows there.
- Reading the last message in To review shows "Inbox zero" as soon as the row folds away.
- The mail list is its full length from the start, so the scrollbar no longer jumps as older mail loads, and dragging it far down loads straight to that point. The Load more button and its "Loading…" flash are gone.
- Switching between Inbox, Sent and Drafts is faster, most of all Sent after scrolling through many pages.
- Clicking a label chip, button or menu no longer leaves a box around it; outlines show only when you move with the keyboard. An opened message's header highlights on hover without an outline, as in the design.
- Sender photos fill their circle instead of showing only their top-left corner.
- Gmail drafts sync again on profiles made before the draft-sync change.
- Every message in Gmail downloads, however large (up to Gmail's own 150 MB limit), including messages with more than 50 attachments. Messages skipped before download on the next sync, and progress no longer lists "unavailable" messages.

## 2026-09-26

- Received attachments share the saved original message instead of keeping a second permanent copy. Previews and downloads reuse a local cache; older duplicate copies are verified and cleaned up after restart. Drafts and offline access are preserved.
- Replies to some Gmail messages, and their drafts, no longer fail to send or save. Messages that still can't be built say why.
- A reply shows a thin progress line along its bottom while it uploads, then a check once Gmail accepts it. It no longer flashes a red error first.
- Reply opens the whole reply box at the bottom of the thread and keeps it there while the thread loads. It no longer closes on its own when the previous reply finishes sending, or right after you discard a reply.
- Reply, Reply all and Forward stay under the thread while you write. Switching turns a reply into a forward (or back) and keeps what you wrote. Boxes open with a short fade, with no jump in the thread above.
- Discarding a new message goes back to where you started it.
- Attachment previews and videos open straight away, even during sync, and sent replies preview their own attachments. The viewer's arrows play every video, video cards always show their first frame, and the attachments row folds away like a month.
- Toggling Inbox months, even quickly with many folded, keeps the clicked header in place.
- Old mail keeps downloading while Gmail history catches up on a bulk change, and that catch-up runs faster. Mail deleted for good in Gmail is skipped without asking Gmail about each message.
- People/Automated works in every account again: label edits no longer wipe the model's answers, and lost answers come back on restart. Senders the model hasn't read show no mark instead of "?".
- People/Automated, labels, day chips, folders and "All N with" switch instantly: the list updates in place, hovering loads the next view ahead, and a quick fade covers the rare wait.
- Empty trash also clears local copies of mail you already deleted in Gmail, and its confirm counts what is here instead of saying 0.
- Mail list rows no longer show a tooltip on hover.
- Settings → Accounts no longer flickers during sync; each account's labels stay put.
- The Calendar search dropdown no longer flickers while you type.
- Done and Delay no longer show "Saved locally · waiting for Google". If Google refuses a change, the reason appears under the reader's buttons.
- Inbox month headers have no tooltip, and showing or hiding a month no longer flashes "Searching…".
- Attach opens the file picker straight away, with no menu first.
- Calendar search has its own box and recent searches. It understands `date:`, `with:`, `title:` and plain words, lists upcoming and recent events, and filters Day, Week, Month and Agenda as you type. CLI: `calendar search --around`.
- Mail download progress shows the real total, a percentage and time left; the account tab's ring shows the same share.
- New mail arrives promptly during long downloads: label changes no longer re-download messages, and new-mail checks get their own slot. The Sync button no longer says "Syncing" while older mail downloads. New mail also arrives while Gmail history catches up on a bulk change made elsewhere.
- Collapsing and expanding Inbox months is instant, and list reads no longer rescan the mailbox during sync.
- Contact card counts every thread the person is on (sender, To or Cc), "All N with …" opens them, and its name and address can be selected and copied.
- Mail polish: alternate row shading, read rows fold out of To review, hover highlights on buttons and folded messages, and a one-message thread's text no longer jumps when its delivery status appears.
- The composer warns when a message mentions an attachment but has none; the event editor warns about overlapping events.
- Settings sits beside the search box, and draft chips get a Show/Hide setting.
- New app icon. The native title bar follows the theme, and the account-colour strip under it is gone.
- The developer console runs `fm` CLI commands against the running app, fills the window and slides in on `~`.
- Open-source preparation: MIT license; packages ship Qt, FFmpeg and Rust crate license texts; new user guide, CLI reference, troubleshooting, privacy and architecture docs; finished plans, internal test harnesses and dead code removed.
- CLI fixes: `unsubscribe` no longer fails on the message-source step, deep commands no longer overflow the stack on Windows, and a late reply to a timed-out request no longer breaks the next one.

## 2026-09-25

- Single-file installers for testers: a per-user Windows setup program (no admin prompt, clean upgrade and uninstall, mail data kept) and a macOS disk image. Linux stays a tarball. Both are unsigned.
- Search matches what you type as written and highlights matches in the list, subject and body. `from:` finds senders and `to:` finds recipients.
- Optional remote search also queries the Gmail account on the server; results open live and nothing is kept.
- Every Gmail draft is an ordinary editable draft. Changes made in Gmail show up within a minute, and discarding deletes it in Gmail after Undo. New messages open inline in the reader; unsent drafts show as chips.
- Answer invitations with Yes, Maybe or No from the email or the event card. Events list guests with their answers and offer Join for Teams, Zoom, Webex and other meeting links.
- Sender pictures (brand icon or Gravatar, otherwise initials), optional, fetched through the HTTPS proxy when one is set.
- Spam and Trash are proper folders with Restore and Delete permanently, which needs full Gmail access. Storage restarts from a fresh schema: delete old profiles and reconnect.
- Reader notices: Unsubscribe for mailing lists (one-click, email or link) and a Load images / Always load images row.
- To review keeps the open item in place while you read; Done, Delay or filing moves it at once.
- Fixes: replies use Reply-To, reminders no longer reappear or chime twice, embedded images are no longer listed as attachments, and current repeating events show in calendars with many old series.

## 2026-09-24

- HTML view renders the HTML that was sent, sanitised, with nothing remote loaded until you ask. Remote images use HTTPS only, optionally through an HTTPS proxy, and hosts can be blocked. CLI: `mail html`, `links`, `proxy`.
- One search box for GUI and CLI with `subject:`, `body:` and `from:`, recent searches and removable chips.
- Inbox is split into To review, Delayed and Done by month. To review counts Inbox only, and Spam is read live from Gmail instead of being synced.
- Accounts show each account's download and local-model progress. Account colours (16 swatches) also mark calendar events.
- Local model: one queue summarizes and labels one email at a time, with a test run and editable prompts. Existing mail is analysed only if you ask.
- Signatures are plain draft text, edited on each account's card.
- Thread view redesign: sender pills that open contact cards, alternating message tones and Summarize in the message header. List rows show "+N" other participants.
- The GUI uses about a quarter less memory and starts faster.
- Metadata-only diagnostic logs, and a developer console with Mail, Calendar, Sync, Model and App scopes.
- macOS fixes: the first account's sync starts, and an old profile is refused at once with a clear reason. Deleting an account no longer breaks Settings saves.

## 2026-09-23

- Local storage is rebuilt on a fresh SQLite schema. Older profiles are refused, so accounts need to be reconnected and re-synced.
- Calendar view switches and paging draw from memory and are several times faster. Use the release build preset day to day; the debug build is much slower.
- New accounts import their Gmail labels once. With a local model set up, synced mail is queued for summaries and labels; history is never marked read automatically.
- Full-window reminders with sound, saved reminder and snooze preferences, and Auto-read per label.
- Manual Sync also catches up Calendar. An All calendars switch and Show all make restricted calendar selections visible.
- Attachment and video viewing with export to Downloads, single and bulk Undo, account editing and reconnect, and editable keyboard shortcuts.
- Fixes: Undo changes only what it recorded, events with reminders off no longer alert, and retention follows Gmail's received date.

## 2026-09-22

- Fixed a crash when moving quickly between messages. The reader prepares text off the UI thread and prefetches nearby threads.
- Quoted reply history is hidden, and each message, including the earlier-messages group, can collapse and expand.
- Faster repeated paging; complex HTML tables no longer block layout.
- Mail list: sender and preview columns, recipient previews, one shared mouse and keyboard cursor, and range selection. Older mail loads as you scroll.
- Account backlog: summarize and label older mail in a chosen date range, with progress and Stop, also from the CLI.
- Calendar day headings show received and sent mail counts.
- A session debug console opens with backtick or tilde.
- More reliable local summaries: malformed model output is retried once.
- Scrollbars always show on the list and thread, elsewhere only when content overflows.

## 2026-09-11 – 2026-09-16 · Foundations

- Rust engine and `fm` CLI with a Qt Quick desktop GUI for Windows, macOS and Linux. Both share one local SQLite store with full-text search, and each has its own lifetime; there is no background service.
- Review-based triage: read on open, Done, untimed Delay, separate accounts and conversation-only browsing, in three themes.
- Google sign-in in the system browser, starting from your email address. Add, remove and restore accounts in the GUI and CLI.
- Gmail and Google Calendar sync, with a choice of how much history to download.
- New message, reply, reply all and forward with attachments, Gmail drafts and explicit Send with Undo.
- Calendar: day, week, month and agenda views; create and edit events, invitations, recurring events, RSVP, reminders and cached event search.
- Optional local summaries and labels through Ollama.
- Packages for all three platforms, with CI on each.
