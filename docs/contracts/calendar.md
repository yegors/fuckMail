# Calendar, feeds and reminders

## D233 — Deleting any event; leaving the editor (Calendar51)

Replaces the rule that every change needs the organizer's copy with one rule per action.

- **Delete** needs a writable calendar and a copy that isn't cancelled. Who organized it, `locked`, the meeting service and the event type do not matter.
- **Edit** is unchanged: the organizer's copy, not locked, an ordinary event, a supported meeting.
- **Answer** needs a writable calendar, your own attendee entry and an ordinary event. `locked` and the meeting service no longer block it.
- **Repeating events.** An invited series offers delete and answer for `occurrence` and `series`. `following` shortens the series' own rule, so it needs the edit rules for every action.
- **Lone occurrences.** An invitation to one day of a series this account doesn't have stands as a single event: it can be deleted and answered, not edited. Its deletion keeps `recurringEventId` and `originalStartTime`, so the day stays gone if the series arrives later; from then on it is changed through the series.
- **Row field.** `organized` (boolean, not on busy rows): this calendar's copy is the organizer's.
- **Card.** `Delete` or `Backspace` on an open card asks to delete it, for this occurrence when it repeats. For someone else's event with guests the confirmation says the organizer and other guests keep it. When the buttons are off, `eventBlockedReason` says why: reconnecting, read-only Calendar access, or paused sync. Overlaps leave out declined events.
- **Editor.** `Esc`, ✕ and opening another event ask before dropping unsaved fields (`eventDiscardConfirmation`). A new event counts once something other than its times is entered. The Discard button doesn't ask. Its delete button names its scope (Delete, Delete this, Delete series, Delete following) instead of Cancel.

Consumers: `live_calendar_writes`, `live_calendar_recurring`, `live_calendar_occurrences`, `calendar_projection`, `EventDetails`, `EventEditor`, `MessageNotices` (through `can_rsvp`); `gui-calendar-controls`.

## D232 — Dragging events (Calendar50)

- **Gestures.** In Day and Week a block follows the pointer by half hours and days; its last 7 px (a quarter of a short block) changes the end instead. A nudge under a quarter hour keeps the time. An event stays at least until the next half hour. A Month row, or an all-day chip in Week, moves by whole days and keeps its time. A press that moves less than 5 px (6 in Month) is a click and opens the card.
- **While dragging.** The original fades and an accent block shows the new times (`calendarMovePreview-<n>`); by day, the target day is outlined and a label follows the pointer. `Esc`, a lost pointer, moving to other dates or a newer version of the event drops nothing. The wheel does not scroll Month and single keys are off. A grid taller than the window scrolls at its edges. Events move only to days on screen.
- **Which events.** `can_edit`, a recurring `edit` scope or `can_resolve_occurrence`, on a writable calendar with Calendar write access and active sync. Busy-only and read-only events stay put.
- **Asking first.** `CalendarMoveDialog` opens when the event repeats or has other guests (resources do not count). Every Calendar write uses `sendUpdates=all`, so it says how many guests Google will email. A repeating event offers the scopes its row permits, this occurrence first, and reads the chosen one from Google before queueing.
- **Series.** Series and following scopes change the time of day only; another day, in the event's own zone, is offered for one occurrence. The repeat rule names its days and the engine does not check a moved start against it.
- **The write.** `moveCalendarEvent` queues the existing conditional edit in the deletion and decline hold: six seconds, the same source, ETag, authority and scope checks, at most eight. It sends `start`, `end`, `all_day` and `time_zone` only (the demo profile's local edit needs every field, so it gets the others unchanged). A moved event keeps its real length across a clock change; a wall time that does not exist is refused.
- **Held moves.** `events`, the timeline, `calendarDayEvents` and the all-day band show the new times at once, with `move_pending` set and editing, deleting and answering off. Until it is sent, dragging again changes the same held write (`move_adjustable`) without asking again, and dragging back drops it. An accepted move stays shown until a row with a newer ETag arrives, or for a minute. A refused or unconfirmed one returns to its place and points to Activity. Closing or disconnecting cancels an unsent move, as for deletions. Search results and reminders keep the old time until it is saved.
- **Hold check.** The recurring source check compares the event without its layout fields, so a hidden neighbour no longer makes a checked delete or decline fail.

Consumers: `MailBackend` (`moveCalendarEvent`, `calendarShift`), `CalendarLayout` (`shiftedCalendarTimes`), `CalendarView`, `CalendarMoveDialog`, `EventDetails`; `gui-calendar-controls`, `gui-calendar-undo`, `gui-integration`.

## D231 — Month scrolls by week; one way back to now (Calendar49)

Changes Calendar46's slide and Calendar44's Month range.

- **Scrolling Month.** A wheel notch over the month grid moves it one week; `Up` and `Down` do the same and give way to a calendar action bound to them. Smaller wheel steps add up to a week (120 units; 180, or 90 px of trackpad travel, for a macOS trackpad), and the remainder is dropped after 250 ms or on a change of direction. An open popup, event card or editor holds the grid still.
- **Range.** `scrollCalendarWeeks` sets Month's first visible week (`calendarScrolled`). The row count holds while scrolling (`calendarMonthRows`). `calendarDate` moves into the month of the middle day: itself while visible there, else today, else that month's first visible day. The title and the dimmed days follow it.
- **Leaving it.** Previous, Next, a picked date, `T`, a search jump or another week start shows a whole month again, as does scrolling back onto the month's own first week. Day and Week open on `calendarDate`; returning to Month with the date unchanged returns to the scrolled rows. The scroll is not saved. A new day never moves a scrolled Month.
- **Reads.** The rows come from the cached six-week month windows under them, merged by account, calendar, event and occurrence, so scrolling over loaded months reads nothing. Over-budget months read exactly the visible range, once scrolling has paused for 150 ms; mail counts wait the same way.
- **Motion.** The rows start where they were and glide one row into place over 170 ms. Reduced motion cuts. The sideways slide now runs only when the shown range changes, not when the date moves within it.
- **Back to now.** `calendarTodayButton`, between the view switch and the date control, reads Today (Day, Agenda), This week or This month. Its width is fixed. It is muted while the view shows now and accent otherwise. `T`, the button and the date picker's link call `goToday()`, which also brings the now line into view, or Agenda's start.
- **Month cells.** The first of a month, and the first day shown, carry the month's short name. A hovered day shows + when some calendar is writable; it opens the editor on that day.
- **Date picker.** The wheel turns its page: a month, or a year in Month. Picking the current month selects today; any other, its first day.
- **Mail counts.** Counts already read stay on their dates while another range for the same account and zone loads.

Consumers: `MailBackend` (`scrollCalendarWeeks`, `calendarSourceWindows`, `requestVisibleCalendar`), `CalendarView`, `ShortcutRegistry`, `KeyHints`; `gui-calendar-search`, `gui-calendar-controls`.

## D213 — keep priority through the occurrence limit (Calendar48)

- Core100 preserves the existing response rank through the per-calendar 1,000-occurrence limit, as well as the 128-series limit. Expanding an early-sorting unanswered invitation cannot consume the output budget before an already admitted accepted series.
- Limited results still report incomplete coverage. Events retained in the result keep their chronological presentation order.

Consumers: Core100 calendar projection, combined Calendar, legacy calendar query and reminder reads. No fixture or protocol change.

## D212 — bounded recurrence expansion (Calendar47)

- A rule is refused as `unsupported_rule` when its parsed frequency is hourly, minutely or secondly, in any spelling, or when it has more than one time of day (BYHOUR × BYMINUTE × BYSECOND over 1). These events show as unsupported.
- The vendored rrule charges every period, including those before the shown dates, against a budget of 400,000 candidates per set; past it the expansion is `limit_exceeded` instead of running on. A set passes on a rule's limited flag. Daily series started in 1970 still expand in about 2 ms.
- When more than 128 series compete for the view, the user's own, accepted and tentative series are kept first; unanswered and declined invitations go first (Core99).

Consumers: `fm_calendar::expand`, vendored rrule (FUCKMAIL-PATCH.md), Core99.


## D205 — moving through dates slides (Calendar46)

- Moving to another day, week or month in the same view slides the header band, time grid and month grid 18 px in from the side the new dates come from while they fade up from 30%, over 220 ms (eased out). A view change, and reduced motion, are cuts. Popups ease in and out as in Mail UI148.

Consumers: `CalendarView`. Mail UI148.

## D193 — reminder actions stay on screen; the alarm stops a minute in (Calendar45)

- **Layout.** The reminder and View screen scroll their details and keep Join, Snooze and Dismiss/Close in a row below them that never scrolls away, whatever the guest list or notes length.
- **Sound.** No reminder sound plays once the event is more than 60 s old: the repeating alarm stops, a playing tone is cut, and a reminder first shown after that point comes forward silently. This supersedes the "repeat cadence" running until the event ends under D163.

Consumers: `ReminderPopup`; NotificationBackendTest.

## D190 — visibility filters; today is followed (Calendar44)

- **Reads.** The grid and Mail timeline read every calendar in `selected_calendars` (all when null), whatever `calendar_account_visibility` says. `current` filters the rows read to the current account (`MailBackend::visibleCalendarEvents`). Changing the visibility or the current account redraws from the rows already read. Contextual Calendar search still asks only for visible accounts.
- **Following today.** A Calendar whose range contains today (Day or Agenda: that date; Week: that week; Month: that month) saves `calendar_date: null`; a timeline on today saves `timeline_date: null`. Null opens today. On a date change (`todayChanged`) a following Calendar moves to today when its range no longer contains it, and a following timeline moves to today. Other dates are saved and kept as they are.

Consumers: `MailBackend` (`calendarQuerySelection`, `rememberCalendarPlace`, `followToday`), `CalendarView.setCombined`; CalendarSearchTest.

## D188 — mail counts kept while hidden (Calendar43)

- Hiding Calendar stops the mail count refresh and drops replies still in flight, but keeps the last published counts. Reopening Calendar shows them at once and requests fresh counts immediately, bypassing the refresh interval once. A different date window or account still shows loading first.

Consumers: `MailBackend` (`setCalendarMailActivityContext`, `refreshCalendarMailActivity`), `CalendarView`; CalendarMailActivityTest.

## D179 — every event shows in the Mail timeline (Calendar42)

- **Rows.** The Mail timeline shows up to three rows. An event goes in the first row where its whole title fits. Otherwise it opens a new row while there are fewer than three. Otherwise it shares a row whose last event it does not overlap in time, choosing the one whose title loses least. That earlier title then ends with an ellipsis where the event starts; hover still shows it whole. Only an event overlapping three others in time is left out of the strip.

Consumers: `TodayStrip`; CalendarSearchTest.

## D166 — no scope banner (Calendar41)

- Calendar no longer names a hidden-calendar or current-account restriction above the grid, and has no Show all button there. The header's All calendars switch does what Show all did: clears `selected_calendars` and sets `calendar_account_visibility` to `all`. This replaces the banner described under Calendar coverage below.
- Month's weekday header is 36 px. It no longer takes the all-day band height, which stays shared by Day and Week so their hour axis does not move.

Consumers: `CalendarView`; CalendarControlsTest.

## D163 — reminders that reach you (Calendar40)

- **Sound.** Every platform plays the same three generated tones: a soft chime when the reminder appears, a loud rising triple (played twice) at one minute, and a two-tone alarm at the start. Windows uses PlaySound; macOS and Linux play them through Qt Multimedia at full effect volume instead of the system beep. The repeat cadence and Mute are unchanged. Headless (offscreen) runs stay silent.
- **Bring forward.** A due reminder asks once at one minute and once at the start, muted or not, and never in View or after it was dismissed or snoozed. Showing the same reminder again at a level already reached does not ask again. The window is restored if minimized, raised and activated. macOS also activates the app, orders the window in front regardless and bounces the Dock icon until the user looks; Windows lifts its foreground lock by sharing the foreground thread's input, briefly makes the window topmost and flashes the taskbar button if focus was still refused; Linux sets the urgency hint. While any reminder is open, macOS holds an activity so App Nap does not delay the countdown.
- **Typing.** For one second after a due reminder appears or comes forward, S, M, Return/Enter and Escape do nothing, and auto-repeat never acts. Clicks work at once. When it closes, focus returns to the item that had it, if that item is still visible and enabled and nothing else has taken focus.

Consumers: none outside the GUI. Real sound and window raising are verified only on a desktop session; tests check when they are requested.

## D146 — search dropdown holds its answer (Calendar39)

- `CalendarSearchPopup` shows the last finished `calendar_search` answer while the next one runs: its matches, "7+", "No events match" and its status. A status the backend sets while busy (opening a match) shows at once.
- The count row shows whenever the text has words to match, meaning anything besides `date:` and an operator with no value. It is blank until the first answer. So the dropdown never collapses between keys.

Consumers: none outside the GUI.

## D144 — Calendar search and the overlap row (Calendar38)

- **`calendar_search` query.** The operators `title:`, `with:` and `date:` start at the beginning of the text or after a space; an operator's value runs to the next operator.
  - `title:` is one phrase matched in the title.
  - `with:` takes one word, or a quoted name. It matches the organizer's address and name and each guest's address and name. A bare address among the words counts as `with:`.
  - `date:` takes one word. It is returned in `terms.date` and never filters.
  - Other words typed together form one phrase, matched in the title or the description. Search 10's rules apply: case, Latin accents and runs of spaces are folded, a phrase starts at a word, and its last word may be partial.
  - Every part must match. A query with only `date:` (or empty operators) matches nothing and is not an error. The 1–32 words and 512-byte limits are unchanged.
- **Response.** It adds `terms: {text, words, title, with, date}`, Core's reading of the query.
- **`around` mode.** `around` (YYYY-MM-DD) replaces `from`/`to`; giving both is `invalid_request`.
  - It lists the next occurrence of each matching event (account, calendar, event ID) from `around` to 366 days on, then the latest in the 60 days before, with `past: true`.
  - It reads in 42-day windows and stops once `limit` + 1 events are found.
  - `from`/`to` in the reply span the whole search, and `coverage` combines the windows read.
- **GUI search** (`CalendarSearchPopup`, "Search events"):
  - It sends `around` = today, `limit` 7, and the selected calendars (only this account's while Show/Hide is on "this account").
  - With text in the box, `filterCalendarEvents(rows, terms)` filters Day, Week, Month and Agenda by the same reading (busy rows drop) and lays out what remains again. The search keeps running while Calendar shows and the box has text, so the filter stays current; the Mail timeline is never filtered.
  - The dropdown:
    - empty: Recent (removable), then "Narrow it down" with `date:`, `with:`, `title:` and examples;
    - a partial operator: completions;
    - a readable `date:`: "Go to <day>", with Today, Tomorrow or Yesterday;
    - an unreadable one: "Use YYYY-MM-DD, MM-DD, today, tomorrow or +7";
    - matches: "N events" or "7+ events", with "↵ keeps the filter on", or "↵ shows this month with them" for `with:` alone; each row shows the account letter, the title, and the day and time; past rows are at 55%;
    - otherwise "No events match".
  - Enter keeps the text, adds it to Recent and closes the dropdown:
    - a readable `date:` opens Day view on that day and keeps the rest of the search (or clears it);
    - `with:` alone opens this month in Month view.
  - A picked match is remembered in Recent and opens as before, by re-reading its day. × clears the search and the filter.
- **Overlap row in the event editor.**
  - `calendarDayEvents(date)` gives the day's visible events from a whole loaded window for the current selection and zone, or none.
  - Timed events whose span crosses the chosen start and end show as "Overlaps A (09:30), B (09:00) +N" in gold. Declined, all-day, busy-only and the edited occurrence don't count.
  - The row hides for all-day events and never blocks saving.

Consumers: Core73, CLI56, Mail UI99.

## D127 — guest answers, meeting URL, answers from the email (Calendar37)

- **`AttendeeList`**, shared by the event editor and the full event view:
  - Order: the organiser (`organizer` email, or the attendee with `organizer: true`), then the other attendees in provider order, then you, for an invitation (`Theme.rsvpOf` defined). On your own event you come first as "Organizer · you". Resources are left out.
  - Each row: a `SenderAvatar` (yours is the account letter on its 22% tint), the name (`displayName` or email), a role tag at 11.5 px, 40% ink ("Organizer", "You", "Organizer · you"), and the status on the right.
  - Statuses from `responseStatus`: Accepted (75% ink), Maybe (55%), Declined (red, name struck through), No reply (40%), and "Invite on save" (gold) for editor addresses the saved event does not have. An organiser without a status counts as Accepted. Your own status follows `Theme.rsvpOf`, including a decline waiting out its Undo.
- **Event editor:** a Going? row below Guests and above Notes, with the 64 px label column: 20 px avatars, 13 px names, 12 px status, 30 px rows. It shows only when the list has more than one person, and uses `guestAddresses` while guests are editable.
- **Full event view:**
  - Rows in order: Meeting URL, Where, Guests, Notes, with 112 px labels.
  - Meeting URL shows `conference_url` without `https://`: 15.5 px ink, a 1 px underline at 25% ink that turns ink on hover. It wraps anywhere instead of eliding and opens through `openLink`.
  - Guests: 24 px avatars, 15 px names, 13.5 px status, 34 px rows. The "With" and "Join" rows are gone.
  - The Join button shows only with a meeting URL, as "Join Google Meet", "Join Teams", "Join Zoom", "Join Webex" or "Join meeting".
- **Answers from an invitation email** (Mail UI93) change the same event state as the card. No goes through the same 6 s decline hold.

Consumers: Mail UI93, Core71.

## D126 — invitation answers, Show declined, Going?, meeting links (Calendar36)

- **Answers.** `Theme.rsvpOf(event)` gives:
  - No value for an event without guests, a busy-only event, or one the account organises.
  - Otherwise "yes", "maybe", "" (not answered) or "no", from `self_response` or your attendee row. Guests with no answer of yours on record count as yes.
- **Day, Week and the mail day strip:**
  - Maybe: 5 px ink bands at 4.5% every 10 px at 135°, over the normal fill; account edge at 60%; title ink 85%.
  - Not answered: transparent, with a 1 px dashed outline at the account colour 45%; edge at 45%; title ink 70%.
  - Declined: transparent; edge ink 18%; title ink 35%, struck through.
- **Month:** the 2 px edge is solid, dashed (4/6) or dotted (2/4). Declined has a grey solid edge, a struck-through title and 40% opacity.
- **Tooltips** add "· Maybe", "· Not answered" or "· Declined".
- **Show declined.** Declined events are left out of Day, Week, Month, the agenda, the day strip and the week all-day row unless `calendar_show_declined` (Core70) is true. Reminders never show them. The header switch follows All calendars and closes the event card.
- **Going?** row: Yes/Maybe/No. Yes is solid ink when chosen; Maybe and No are raised. Nothing is chosen before you answer.
  - No, on a live event, calls `queueCalendarDecline(request, event)`. The event hides at once with "Declined “title”" and 6 s of Undo; then the RSVP write runs.
  - After Google accepts, the event stays hidden until its source changes or it disappears, or 60 s pass. A failed write shows "Decline needs attention. …".
  - Undo shows "Decline undone". A changed event or calendar cancels, with "Decline cancelled because the event or calendar changed."
- **Card buttons.** Edit (pencil) and View on the left. Delete (bin, red on hover), or Delete this / Delete series, on the right. The right group wraps below when both do not fit.
- **Meeting links.** `fm_calendar::meeting_link(text)` finds https links for Teams, Zoom, Meet, Webex, GoTo, Whereby, Jitsi and Chime. `conference_url` falls back to the location, then the description.
- **Full event view.** Notes are selectable rich text; links open through `openLink`.

Consumers: Mail UI92, Core70.

## D124 — every relevant series, answers you have not committed to (Calendar35)

- Finished series (UNTIL before the shown dates) and series starting after them no longer count against the 128-series view budget (Core69); a calendar with hundreds of past series shows its current ones.
- A calendar with retained failed events gets one full re-read per engine run; timed events that end when they start import (Core69). Until a calendar's full import completes, its events offer no Edit, Delete or RSVP.
- Commitment: `self_response` tentative or needsAction draws the block hatched inside a hairline with a lighter title (Day/Week, strip), italic lighter text in Month, and "Maybe" / "Not answered" in Day view's subline, the agenda and tooltips. Declined events are at half opacity with a struck-through title and are never the strip's "next".
- Event card: View uses the shared button icon layout (`calendar` icon). Notes stored as HTML read as text (line breaks, bullets, link targets) in the card and the full event view.
- Reminders: the notification context leaves out source revisions; a busy or unsent poll keeps the overlay; a reminder and level already sounded stays silent when shown again; Snooze and Dismiss forget it.

Consumers: Mail UI90, Core69.

## D123 — event card, full event view, weekends (Calendar34)

- **Card.** Notes preview up to three lines with a notes icon, full text on hover. Actions Edit · View · Delete, outline (View with an icon). `showEventInDay(event)` opens Day view on the event's day with its card beside the block (Inbox clear's NEXT link).
- **Event view** (View, and reminders). 720 px wide, 36 px title, 16 px time, 14 px labels in an 84 px column, 15.5 px values; Notes row pre-wrapped, scrolling past max(360 px, 36% of the height). Countdown to the real start: m:ss, h:mm:ss, Nd h:mm:ss, Ny Nd h:mm:ss at 96/80/64 px; "Upcoming", or "In progress · Started h:mm ago" in neutral ink; "STARTING NOW" in the last minute. Ended: "This event is over" and "Ended", only Close. No Snooze, no Open event; Join only with a call link. Sounds play only when the one-minute or start point passes while open.
- **Editor.** Notes is a labelled row (64 px label `inkAlpha(.45)`), at least 176 px, resizable, placeholder "Agenda, dial-in — anything guests should see".
- **Grids.** Week and Month shade Saturday and Sunday (22% shadow) with day numbers at 60% ink; Month's Sat/Sun headers 30% ink; Month numbers 20 px Medium −0.02 em; no accent on the month axes; the working-hours arrows are removed. The top-right New is removed (click an empty slot or press n).

Consumers: Mail UI89.

## D120 — now lines and the 24-hour default (Calendar33)

The timeline and Day/Week fallback range is 0–24 (Core67's default preference). Day and Week draw the now line in today's column (unchanged) and call `revealNow()` when the view becomes visible, when the grid completes and when the view, range start or today changes: if today is shown and the line is outside the viewport, the grid scrolls so it sits a quarter down. Manual scrolling is kept otherwise. Month's today cell orders finished timed events first, then all-day and upcoming ones; the line is drawn before the first unfinished row (above the first row when none has finished) or after the last shown row when all have finished, so just after midnight it sits at the top. Mail UI87 owns the day strip. Consumers: Mail UI87, Core67.

## D118 — header dates (Calendar32)

Day view's title is "{Today|Tomorrow|Yesterday} · dddd MMMM d yyyy", the relative word only when it applies. Week view keeps "Week N" with the subtitle "d MMMM yyyy – d MMMM yyyy". Day and Month views have no subtitle; the event count and account summary line is removed. Consumers: Mail UI85.

## D106 — valid long reminder identities (Calendar31)

Reminder queries and acknowledgements use Core58's dedicated 1,024-byte calendar and 8,192-byte occurrence limits, including serialized recurrence identities longer than 256 bytes. A valid long identity must survive poll, shown acknowledgement, snooze, resumed poll and dismissal without generating an IPC error. Existing exact receipt identity and permission/due-time validation remain. Consumers: Core58, native running-client reminders, CLI and Quality76; schema, fixtures and protocol unchanged.

## D093 — published staging payload release (Calendar30)

Publication clears successful `calendar_sync_items.json` in its transaction after durable source/catalog projection. Failed items retain their raw JSON; item fingerprints and run/page headers remain for replay, coverage and diagnosis. No published source or observation semantics change. Core51 owns schema32 and Quality68 owns interrupted-publication/reopen evidence; Mail UI67 and CLI42 consume the same responses. Fixture0/3 and protocol1 remain unchanged.

## D092 — account badges and inherited reminder fidelity (Calendar29)

Timed, nonoverlapping event blocks show a 14px account initial at the top right; all-day and crowded blocks omit it. The full-window reminder keeps the supplied status/countdown/title/detail/action order, horizontal wrapping actions, red escalation frame and existing durable snooze/dismiss behavior. Calendar key bindings consume the shared editable shortcut map. Local read/write account choices narrow event authoring while retaining provider grants for reconnect. D089 startup/manual catch-up and D090 selected-account counts/All calendars/defaults remain required. Consumers: Core50/Mail UI67/CLI42/Quality67; schema31, fixtures0/3/protocol1.

## D090 — Calendar counts, account scope and scheduled reminders (Calendar28)

Calendar day, week and month headings show a small received/sent pill for each nonfuture date using only the selected mail account, regardless of the All calendars event switch. Hover names the counts and account; activation opens Mail. The month pill sits at the cell's upper right; activating empty cell space opens that date in Day view, while an event still opens its own details. The header's labelled All calendars switch saves all-account versus current-account event visibility. A pre-existing narrower calendar selection keeps the switch off and the hidden-scope notice visible until Show all or switching on clears that selection. The previous duplicate Settings row is removed.

Settings persist Default reminder (5/15/60 minutes, initially 15) and Snooze for (1/5/10 minutes, initially 5). New events preselect the default; existing edits keep their stored reminder. A due event without its own lead uses the default. Running-client reminders occupy the viewport with live countdown, occurrence details, join/open, snooze, dismiss and keyboard actions. Snooze stores its absolute return time and can return after start; dismissal remains durable. The alert escalates at one minute and displays elapsed time after start. Only active permitted occurrences alert; first discovery of old events never causes a historical burst. Reminder sound uses distinct initial, imminent and started patterns, follows the escalation cadence, and supports mute. Consumers: Core49, Mail UI66, Quality66; schema30, fixtures0/3 and protocol1 unchanged. Other-host sound delivery remains an evidence gate.

## D089 — Calendar catch-up and hidden scope (Calendar27)

Starting an active Google Calendar sync owner performs a catalog and event delta pass immediately, including after GUI restart; an event published by another client must reach the local cache without waiting for a new local write. Explicit Sync forces a catalog and event delta even if the normal cadence has not elapsed, and a failed forced pass retains that request for retry. The existing token/full-page publication, permissions, quotas and error rules apply. Calendar selection remains an intentional local display choice: when selected calendars or the current-account scope hide permitted calendars, the Calendar view names the restriction and offers Show all. Show all clears `selected_calendars`, sets `calendar_account_visibility` to `all` and restores the view's combined-account mode through the existing preference boundary. It never changes provider subscriptions, permissions or stored event data. Consumers: engine, Mail UI65, Quality65; schema29, fixtures0/3 and protocol1 unchanged. Live mailbox readback remains a separate gate.

## D083 — mail counts on Calendar (Calendar26)

Day, week and month show each date's received and sent email counts below its date heading. Counts use the Calendar display zone and the existing combined/selected-account toggle, independently of individual calendar visibility. A small mail icon and muted text match the surrounding Calendar; narrow columns use down/up arrows with explicit received/sent wording in the accessible name and tooltip. Hover or keyboard focus explains cached coverage, account scope and timestamp choice. Loading/unavailable values remain distinct from zero. Mail queries are read-only and do not change event, reminder or review behavior. Consumers: Core46/Mail UI59/CLI40/Quality60; schema29/fixtures0,3/protocol1 unchanged.

D070–D071 / P2-UI3 (Calendar25): Show/Hide other accounts applies the same effective selected-calendar set to Calendar, the Mail timeline and contextual Calendar search. Account/catalog changes invalidate stale queries without modifying individual choices, sync or reminders. The timeline requests a bounded three-day cached range through `calendar_combined`, clips each day in the display zone and retains only preceding/current/following projections. Navigation may reuse an already cached neighbor while the next range refreshes. Selection/zone changes discard incompatible projections; late replies cannot restore them. Every projection applies pending deletion Undo. Consumers: Core41/Mail UI48/CLI36/Quality48; Gmail21/schema28/fixtures0,3/protocol1 unchanged.

D066 / P2-UI3 (revision 23) adds six-second Calendar deletion Undo before the existing conditional Calendar command. The native queue preserves the confirmed account, event/recurring scope and revision, temporarily hides only matching Calendar/timeline/search rows, and restores current projections on Undo. Close/disconnect cancels unsubmitted deletions; invoked requests retain existing durable recovery. Schema28/fixtures0,3/protocol1 unchanged. Scoped native Calendar Undo, editor/layout, search, occurrence, reminder and existing Send/draft Undo checks pass, along with configured relocated package151. The full prototype goal remains open; see D066 and the prototype execution record.

D059 / P2-UI3 presents multi-day endpoints and common recurrence presets plus custom weekday, weekly interval and end-date controls. Authoring uses the existing conditional provider request and recurrence validator. Preserve unchanged source rules, original occurrence identity, private fields and uncertain-outcome recovery. New persistence fields require a scoped shared boundary before implementation.

P2-UI3 editor options extend the existing version-two/four field object additively: `reminder_minutes` is null (none) or an integer 0–40320 for one popup reminder; `availability` is `busy` or `free`; `conference` is `google_meet` or `none`; `convert_time_kind:true` explicitly permits complete timed/all-day endpoint replacement. Omission preserves the exact provider field. Unknown/multiple reminder setups remain “Keep existing” until changed. Google Meet creation derives its unique request ID from the frozen Calendar operation ID and retains it through retry/reconciliation; a pending or failed conference is never shown as a working link. Conference removal clears conferenceData. Conversion explicitly clears the opposite endpoint kind and validates any retained/replaced recurrence against the new start. Existing valid v1–v4 intents and receipt bytes are unchanged; no SQL migration or new background lifetime. Core 34, Calendar 22, Mail UI 37 and CLI 28 consume this extension through the shared command. Generated-provider request/readback and native form tests are required; live Google results remain a separate check. Provider fields follow the [Events resource](https://developers.google.com/workspace/calendar/api/v3/reference/events) and [conditional PATCH](https://developers.google.com/workspace/calendar/api/v3/reference/events/patch).

State: Draft · Revision: 28 · Updated: 2026-09-23 · Implementation: D090 scoped Core/native Calendar checks pass; configured package and other-host sound remain open. Core49/Mail UI66/Quality66; schema30/fixtures0,3/protocol1 unchanged. D089 actual event readback remains open; historical evidence retains its original scope.

D043/D044 live UI repair: refresh the Calendar catalog when its published generation changes and allow an already-open new-event editor to receive its first writable target without losing typing. Preserve an established target across reorder/withdrawal. Recurring UI authority uses an observed policy epoch, independent of ordinary source bookkeeping revisions: membership, effective permission, write/create eligibility and time-zone transitions advance it, including revoke/restore cycles. Retain lifecycle, exact projected occurrence, scope/action, fresh engine proof and conditional write fences. Timed/all-day/timeline event blocks support native accessible activation; dropdown options expose their visible names. Consumers: Calendar 21/Mail UI 27/Quality 25; Core 27/Gmail 13/Platform 15/CLI 21/Search 5/schema 20 and fixtures 0/3/protocol 1 unchanged. Focused regressions and real UI outcomes are recorded in the Phase 2 execution report; whole-area acceptance remains open.

D039 implements Find an event as cached search in an explicit displayed date range of 1–42 days. calendar_search accepts query/from/to, optional calendars and limit 1–100, preserving the calendar_combined visibility, permissions, privacy, range and projection bounds. Match at most 32 case-insensitive whitespace-separated AND substrings across title, organizer/attendee display names and addresses, location and description; query is nonblank and at most 512 UTF-8 bytes. Search only permitted projected fields and exclude busy-only rows. Deduplicate the same occurrence across day segments. The response retains events/from/to/time_zone/revision/coverage/continuation:null and adds query, limit, has_more and total for the returned rows. No all-history or live-search claim follows from a bounded cached result. Consumers: Core 27/Calendar 20/Mail UI 25/CLI 20/Quality 23; schema 20, Platform 14/Gmail 12/Search 5, fixtures 0/3 and protocol 1 unchanged.

D038 acquisition evaluates catalog, event-detail and free/busy grants independently, including broad Calendar read-only grants. Catalog-only access discovers calendars without detail requests; free/busy-only access exposes busy intervals without event details; detail access without catalog permission can refresh already discovered calendars but invents no primary-calendar identity. Active cached views combine OAuth grants with the retained provider ACL; read-only grants never enable writes, and explicit archives remain readable. Existing quota, preparation seats, connection/lifecycle fences and explicit sync ownership remain unchanged. Restricted app-created/owned/public scopes are not treated as blanket detail access. Scope meanings follow Google's [CalendarList](https://developers.google.com/workspace/calendar/api/v3/reference/calendarList/list), [events](https://developers.google.com/workspace/calendar/api/v3/reference/events/list) and [free/busy](https://developers.google.com/workspace/calendar/api/v3/reference/freebusy/query) authorization lists; focused fixtures and final package checks are still required.

D038 reminders reuse the selected, permitted combined occurrence projection. Cancelled, busy-only and self-declined events are excluded. Soon begins exactly five minutes before the actual timed start; Now covers the start through one minute afterward. All-day reminders use 09:00 in the saved display zone. Queries do not create receipts or replay missed history. A shown receipt requires current due eligibility and enabled preferences; durable shown/dismissed identity includes account, calendar, occurrence and exact start, so rescheduling creates a new reminder identity. Explicit dismissal and Join may acknowledge any currently permitted selected occurrence, including future/past events and alerts-off mode; dismissed replay remains idempotent. Join uses the fresh acknowledgment's event URL. Neither receipt changes Google data nor proves invitation or operating-system notification delivery.

Revision 18 applies D037/P2-06C: provider-verified one-occurrence organizer edit/cancel through the existing conditional journal. Resolve account/calendar/series and typed original start, verify an instance hint or bounded instances lookup (250 entries/page, four pages, one match, no moved-instance-hiding actual-time filter), then require a fresh full instance and validated current master proof. Date and timed identities stay distinct. All-day provider-query serialization remains unverified; use a verified hint or bounded enumeration. Retain the existing two preparation seats and quota-before-memory order with metadata-only handoffs between requests. Inherit master privacy/cancellation and reject unsupported/locked copies. Preserve unedited fields and send_updates:all; version 3 identity/proof freezes do not change v1/v2 receipts. Sparse cancelled exceptions may be read evidence without ETag but cannot authorize writes. Preserve cancellation suppression for a retained current parent across full refresh/reopen, including ACK-derived tuples with truthful provenance. Existing bounded projection and permission/catalog/lifecycle gates remain. Consumers: Core 25/Mail UI 23/CLI 18/Quality 21/schema 19; Gmail 12/Platform 13/Search 5, fixtures 0/3/protocol 1 unchanged. Series/following, recurring self-RSVP and running-app reminders remain separate.

Version-three read reconciliation may qualify its current master/source using permitted Calendar detail reads after write-grant loss. Editable lookup finish and operation stage/start independently require writable organizer eligibility. Current private-master, catalog, permission, connection and lifecycle fences still apply; read authority cannot authorize a mutation. Version-one/two behavior remains unchanged.

A version-three DELETE acknowledgment supplies no fetched source. Its cache cancellation tuple comes from the immutable dispatch and records `source_origin: dispatched_occurrence_identity`. The event-state observation stores a bounded `acknowledged_occurrence_cancellation` envelope with request identity and derived tuple. A later provider observation replaces that envelope with its exact fetched JSON; neither the envelope nor a sparse cancellation grants write authority.

Revision 17 applies D036/P2-01B lifecycle to Calendar. Ordinary combined calendars and active completeness calculations exclude removed accounts; explicit cached account-scoped archive inspection retains permitted source/receipt history. New acquisition, preparation, dispatch and publication require active lifecycle as well as existing connection, permission, membership, ETag and source fences. Exact late responses and uncertainty recovery remain durable while removed accounts cannot publish current views or automatically retry. Removal deletes no Google calendar/event and sends no invitation. Restore preserves local identity without starting sync or reminders. Recurrence and running-app reminders remain separate required packets. Consumers: Core 24/Gmail 12/Calendar 17/Platform 13/Mail UI 22/CLI 17/Quality 20/schema 18; Search 5, fixtures 0/3/protocol 1 remain unchanged.

Revision 16 applies D035/P2-06B ordinary organizer invitations. Existing create/edit/delete and self-RSVP use the same command/journal boundaries; recurring mutations and conference creation remain separate. Omitted attendees preserves the roster; a supplied string array is the complete removable guest set, with empty meaning remove all removable guests. Preserve organizer/self identities and supported unchanged guest metadata/RSVP. Bound the roster to 50 participant identities including its implicit organizer when no organizer row is present (at most 49 new guests on creation). Retain read-only identity metadata in source, but submit only writable attendee fields; protected membership stays present and unchanged. additionalGuests is preserved metadata, not an additional address row. Refuse incomplete, duplicate, missing-address or asynchronously expanding rosters when replacing membership. Keep conditional PATCH, fresh ETags, retained label/version, conference and attachment semantics and send_updates:all. New versioned intent reconciliation uses exact guest membership/removals or the authenticated self response, and terminal reconciled means observed state matches, never provider acknowledgment or notification delivery. Preserve legacy receipts and no-retry uncertainty. Consumers: Core 23/Mail UI 21/CLI 16/Quality 19/schema 17; fixtures 0/3/protocol 1 unchanged.

Version-two outcome checks compare explicitly supplied desired fields even when an unchanged value was omitted from the HTTP patch. Creation accepts either provider representation of its protected organizer, while requiring the exact requested guest set; ordinary edits cannot use that exception to hide an added or removed guest. A definitive late response from the exact dispatched attempt may strengthen retained evidence after abandonment, without permitting a resend or bypassing current cache-publication fences. A reconciliation read captures a separate publication fence after current permission validation and before fetching the source. Its observed result may update the cache only while that connection, permission epoch, source revision and effective catalog membership remain current; it never rewrites the original dispatch lease. A completed catalog that omits the calendar also blocks publication and staging expiry, even if stored event-scope stamps did not change. Legacy version-one interpretation remains unchanged.
Revision 15 connects the existing native editor/details/activity surfaces to live conditional operations. Account grant/connectivity and active sync are separate from exact per-event permission/type eligibility. Forms submit only changed fields, retain authored input on pending/conflict/error and close only for actual accepted/acknowledged provider results. Unknown work uses explicit reconciliation; only proven-unsent prepared or ready work can resume its immutable request. Explicit abandonment discards local intent without claiming remote reversal. Activity projects bounded fields without loading full dispatch bodies. Long provider requests use an independently authenticated GUI-owned connection, leaving local navigation available. Source projections expose truthful create/edit/delete/self-RSVP capability for the tested subset; complete recurrence/invitation handling remains required. Consumers: Core 17, Gmail 7, Mail UI 15, CLI 10, Platform 11 and Quality 11; shared schema 11, fixtures 0/3 and protocol 1.

Revision 14 applies D023/Core 16/schema 10. Calendar pages share two preparation permits across accounts, acquired after quota admission and retained through HTTP, off-writer preparation and bounded Store publication. Page hashing/serialization happens once; chunk normalization, sparse-source merging and catalog-finalization preparation run off the writer, whose SQL rechecks connection/run/permission/source stamps. Page JSON remains bounded at 16 MiB and ordinary chunks at 32 items/1 MiB. Prior source byte lengths are checked in SQL before copying; merged serialization is capped at 32 MiB before normalization. These are logical byte bounds, not measured physical allocation/RSS limits. Existing SQLite projection triggers still contribute measured writer cost.

Live writes extend the existing journal with frozen intent, versioned claims and separate accepted/unknown/conflict/rejected outcomes. Conditional edits preserve omitted provider fields; creation freezes a Google-valid client event ID. Recording a late exact-attempt outcome is allowed after disconnect, while publishing it requires current permissions and connection. A scheduler cooldown proven to have prevented HTTP returns only that exact claimed attempt to the existing ready state; it cannot masquerade as an uncertain submission. Quota reservations survive memory/token waits, and actual dispatch starts their rolling charge. Local fake acknowledgments cannot consume live operations. The first nonrecurring CRUD/self-RSVP slice is followed by the still-required recurring/invitation/following-series workflows; uncertain writes are reconciled explicitly and never blindly replayed. Consumers: Core 16, Gmail 6, Mail UI 14, CLI 9, Platform 11 and Quality 11; live fixture 0, synthetic fixture 3 and protocol 1 remain unchanged.

Revision 13 applies D022/Core 15. Live pages stage bounded chunks into generation-tagged slots in the existing source/event-state tables; exact page receipts advance continuation only after all items are durable. A short final transaction publishes the generation and sync token together. Full replacement proves absence only after a complete identifiable inventory; malformed or missing-ID items retain explicit incomplete coverage. Interrupted/410 runs preserve the previous published view and authored-operation journal. Catalog restrictions apply immediately and invalidate older page leases. Source staging alone does not invalidate the visible calendar model.

`writerWithoutPrivateAccess` is a distinct domain permission: public events may be editable, private events remain busy-only and immutable, and private-master restrictions carry through recurring exceptions. Indexed candidates include moved exceptions and their parent masters; restricted orphan exceptions fail closed. Bounded free/busy windows have their own freshness/error coverage and no fabricated event identities. Live display uses a validated IANA time-zone preference; synthetic Toronto fixtures retain their meaning. Calendar provider IDs/tokens use scoped bounds rather than expanding all IPC identifiers. Consumers: Core 15, Gmail 5, Mail UI 14, CLI 8, Platform 11, Quality 11; schema 9 metadata, live fixture 0, synthetic fixture 3 and protocol 1.

Revision 12 prepares D020/Phase 2's real Google Calendar adapter alongside Gmail. Reuse normalized source/recurrence, the Core journal and all current native/CLI views. Live discovery and permission revalidation include primary, secondary and shared calendars, full permitted details, read-only/free-busy/private states and `writerWithoutPrivateAccess`; unknown roles fail closed. Catalog token deltas alone do not establish ACL/time-zone freshness. Known access loss must redact every view, tooltip/search and CLI projection without granting rights from combined display.

For detail calendars, retain unexpanded masters/exceptions and original provider fields with durable staged pages, fixed sync scope and a final committed token. Handle empty intermediate pages and 410 replacement without losing local intent or declaring an incomplete snapshot empty. Use indexed bounded window expansion rather than scanning/rejecting an entire large source inventory; remove fixed display-zone assumptions. Limited-access calendars use bounded free/busy snapshots with per-calendar errors/freshness and no invented event identities. Endpoint-driven scopes include calendar.events, calendar.calendarlist.readonly and calendar.events.freebusy for that path; additional catalog/settings scopes require a real method need. See [current Google evidence](../research/calendar.md#phase-2-planning-inputs).

Real create/edit/cancel/self-RSVP use capability checks, durable operation identities, ETag preconditions and field-preserving requests. A stale edit retains authored fields. Conference preservation requires Google's request semantics, including conferenceDataVersion=1 after full source acquisition; new Meet creation is separate. One-occurrence/series/following edits have distinct tests; following splits are not atomic and require durable partial-progress/exception recovery. Calendar alone requests invitation notifications; sendUpdates=none is not a dry run. First live writes use no-attendee disposable calendars, followed by explicitly approved controlled recipients. Reminders/Join acknowledgments are local and occurrence-scoped, stop with the GUI and never imply RSVP or attendance. Consumers: Core 14, Gmail 4, Mail UI 14, CLI 8, Platform 11 and Quality 11. Exact next fixtures/protocol are settled before code; this planning revision changes no runtime schema.

Revision 11 applies D018/P1-09's second September 12 reference. The shared `timeline_position` preference selects a Mail-only header strip below the top bar or footer strip; navigation, coverage, source permissions and the independent timeline date are unchanged. Event details open into the available Mail area, and the editor reserves the strip's actual edge. `default_event_duration_minutes` (30, 45 or 60; default 60) initializes a new event only; opening an existing event preserves its saved times, and changing preferences does not rewrite an open form. All calendar surfaces consume the shared theme and rounded text-size scale. Full-day grids, selected-calendar visibility, bounded nonrecurring mutations and self-RSVP retain their existing semantics. Consumers: Core 13, CLI 7, Mail UI 12, Platform, Settings and native acceptance tooling; schema 7/fixture 3 are additive and do not reseed older profiles. This revision describes the implementation boundary, not a passing native or package result.

Revision 10 applies D016's September 12 full-day Calendar layout: day/week grids cover 00:00–24:00 and initially show midnight, while Mail timeline hours remain configurable. Retain legacy `calendar_start_hour`/`calendar_end_hour` values through the shared store and CLI for compatibility; they do not change the native Calendar span and have no native settings controls. Week start and selected-calendar visibility remain functional local preferences. Consumers: Core, Mail UI, CLI, Platform and native acceptance tooling. This wording and its implementation do not establish new runtime or visual acceptance.

Revision 9 implements the P1-00/P1-04/P1-06 local boundary in schema 5, protocol 1 and fresh fixture 2. Combined permission-filtered queries, calendar catalog, bounded create/edit/self-RSVP and durable fake acknowledgments share the existing calendar store and journal. Native day/week/month/agenda, details/editor and the independent mail timeline consume that boundary; their integrated runtime and visual acceptance remain separate from the passing domain tests. Consumers: Core, Mail UI, CLI, Platform and Quality. Phase 1 execution evidence, kept in Git history, records the measured scope; existing fixture-1 profiles are preserved without reseeding or permission elevation.

Revision 8 applies D014 and the Phase 1 plan: a combined calendar with full permitted details, day/week/month/agenda and event details, a browsable timeline only in Mail, and bounded nonrecurring create/edit plus self-RSVP through both clients. Consumers: Core, Mail UI, CLI, Platform and Quality. Current runtime remains schema 4, protocol 1 and fixture 1; the existing public calendar API is still read-only and account-scoped.

Revision 7 records the integrated Phase 0 experiment. Completed fake Google batches, retained cancellations and ETag-scoped edit/RSVP acknowledgements now commit through Core. Account/calendar permissions and time zones reach the same GUI/footer/CLI projection, and ACL changes advance the polling revision atomically. Consumers: Core, Gmail, Mail UI, CLI and Platform. Live sending and full interactive event editors remain later gates.

Revision 6 records D012’s implemented experimental slice. Google-shaped source events now feed the shared read-only CLI/week/footer projection. Independent recurrence, permission, edit-plan and sync-cursor tests live in [fm-calendar](../../crates/fm-calendar/README.md), including a documented upstream DST correction. Live Google editing, reminders and provider-store orchestration remain incomplete. Consumers: Core, GUI, CLI and Gmail.

Revision 5 applies D011: the latest week reference and shared today footer across mail/calendar/settings guide the initial slice. A fixture week is proposed before full calendar editing; pictured settings switches have no specified behavior. D009's Google-first/deferred-feed scope remains. Affected consumers: Core, Mail UI, Platform, CLI and Quality.

Owner: F — Calendar. Accepted scope and proposed behavior are separated below; concrete APIs, libraries and outstanding choices await the relevant feasibility work. See [contract workflow](README.md).

## Build boundary

| Boundary | Responsibility |
| --- | --- |
| Owns | Google Calendar first, later read-only feeds; event/occurrence semantics, all views/search, edits/invitations, current/next status and reminder acknowledgements |
| Consumes | Core event/version store and account identity, provider changes and mail invitations, Platform notification/lifecycle facilities |
| Produces | Bounded combined occurrence/search views and browsable mail timeline with account/calendar identities, date/time-zone context and coverage; permission-aware actions, conference/location fields and occurrence reminder intents |
| Independent start | Calendar/ICS fixtures and mocked local API, including recurrence exceptions, time zones and simultaneous events |

Related: [core](core-storage.md), [Gmail](gmail.md), [platform](platform.md), [calendar research](../research/calendar.md).

Revision 3 records the closer nonfinal week/strip direction and its handoff gaps. Affected consumers/partners: Mail UI (footer placement and shared shell), Core (bounded permission-aware occurrence views), Platform (time/focus/lifecycle) and CLI (same permitted calendar fields and operations). No default overlay selection, final layout or new API is accepted.

## Phase 1 local boundary

The full calendar and mail timeline combine connected accounts, showing full event details wherever the account's permissions allow them. Mailbox selection remains separate mail navigation. Every event keeps its account, calendar and occurrence identity; a write explicitly chooses that owning account/calendar. Provider-limited free/busy or private events remain restricted before data reaches any view, tooltip, search result or CLI response. Combined display does not grant editing rights or flatten independent account identities.

Reuse the existing normalized recurrence/permission projection and tested overlap/day-clipping logic. Add day/week/month/agenda and event details, including conference URL and physical location as separate fields. The mail-only timeline browses previous/next days and has a Today action; its date is independent of full-calendar navigation. Keep a visible date/time-zone context and truthful incomplete/empty state. Persist bounded calendar visibility/navigation and view preferences through Core's typed boundary.

The first write slice creates and edits nonrecurring events and changes the signed-in attendee's own RSVP using a deterministic local fake acknowledgement. The supported field set, validation, calendar selection and operation/capability shape are specified below. The implementation reuses existing edit/RSVP ETag checks and the Core journal; create adds equivalent identity, permission, replay and acknowledgement handling. A GUI action and its CLI equivalent must produce the same durable event/operation result, with client parity verified separately from domain tests. Pending or stale outcomes remain visible and cannot trigger duplicate invitations. Live Google writes, calendar search and recurring one-instance/series/following edits are later gates; Phase 1 still reads and preserves recurrence correctly.

### Implemented typed boundary

| Method | Scope and fields | Result and rules |
| --- | --- | --- |
| `calendar_sources` | Global, empty parameters | Catalog with `account`, `calendar_id`, `name`, account name/email, zone, permission, writable capability, revision and coverage. Selection never follows the active mailbox. |
| `calendar_combined` | Global, `from`/`to` half-open ISO dates; optional `calendars` | Omitted selection reads typed preferences; `null` selects all sources, `[]` selects none, explicit `{account,calendar_id}` identities select a bounded subset. Returns events, range/zone/revision, coverage and `continuation:null`. At most 42 civil days, 5,000 aggregate retained visible sources and 1,000 aggregate occurrences; exceeding a bound fails explicitly without truncation. A six-week range crossing autumn DST is valid; the elapsed interval also has a 43-day hard guard. |
| `calendar_write` | Owning account; `request_id`, `kind`, `calendar_id`; edit/RSVP also `event_id`, `expected_etag` | `create`, `edit` and `rsvp` use the existing journal. Create has a stable identity derived from account/calendar/request ID. `prepare_only:true` leaves durable pending intent; otherwise the deterministic local acknowledgment follows preparation. Source ACL/ETag is checked again before publication. |
| `calendar_write_ack` | Owning account and existing `request_id` | Replays exactly once or completes the prepared local intent. A completed request returns its durable result; a conflicting reuse fails. No provider call or invitation is sent. |
| `calendar_operations` | Owning account; optional `limit` 1–100 and returned `cursor` (`acknowledged` boolean, positive `before_id`) | Public pending/failed operations first, then fake-acknowledged receipts, newest first within each group; `continuation` is null or the next cursor. Native Local activity provides Load more so older pending operations remain reachable after restart. Errors are `{code,message}` or null. Raw retained source, attendees and prepared bodies are not included. |

Create/edit `fields` contain title, start, end, all-day flag, IANA time zone, location, description, conference URL and optional attendee email list. Title is nonblank and at most 512 bytes; location 2,048 bytes, description 32,768 bytes, HTTPS conference URL 2,048 bytes and attendees at most 50 addresses. Timed endpoints require offset-bearing RFC3339 values; all-day endpoints use dates and an exclusive end. End must follow start. Unsupported fields and all recurring mutations fail explicitly. RSVP accepts `accepted`, `tentative` or `declined` for the stored self attendee only. Editing an unchanged attendee preserves its self flag and response metadata. The native form retains entered fields when validation, permissions or a stale ETag rejects a save, and keeps the chosen account/calendar identity stable if the catalog changes.

Every projected row retains account/calendar/occurrence identity. Nonrestricted nonrecurring rows additionally expose event identity, ETag, edit/RSVP capabilities and the self response; busy-only rows do not acquire those details during enrichment. Conference URLs and physical location remain separate. Combined coverage distinguishes completed cached inventory, incomplete inventory and denied calendars; `complete` never claims live synchronization. Native date/visibility changes clear segments from the previous range before a new reply arrives. An unavailable or stale cache is labeled, and its details cannot be opened as a current snapshot. The calendar and timeline maintain separate scoped request state.

Acceptance exercises the aggregate query bounds above, permission changes, duplicate provider IDs across accounts, DST, all-day/overnight spans, overlapping lanes and a displayed month/week that excludes today. Identity/details must match all views and the CLI, with explicit failures for unsupported writes, restart/replay and stale-revision handling. No live account, model, reminders service or external subscription is required for this local slice.

## Calendar

The first milestone implements Google Calendar only. External iCalendar URL subscriptions and their refresh/cache/UI/CLI gates below are explicitly deferred until Google GUI/CLI dogfooding. Google recurrence strings, time zones and invitation semantics may still use iCalendar representations; that necessary parsing is not the deferred subscription feature.

Calendar correctness is a dedicated MVP gate because unreliable Google integration is a primary reason for building the product. Keep Google calendar operations native to the Google API and event permissions explicit. Shared calendars must show events and permit edits only to the extent the account is allowed.

| Workflow | Proposed acceptance detail implementing the confirmed requirement |
| --- | --- |
| Views | Day/week/month/agenda use the same event state and preserve calendar identity; calendar visibility is selectable; compact expandable all-day rows show hidden counts; simultaneous/overlapping events remain visible |
| Find an event | Search cached title, organizer, attendees, location and description within selected calendar visibility; show search coverage and navigate to the matching occurrence |
| Create/edit | Timed/all-day events, correct target calendar, time zone, title/location/description and attendees; deletion/cancellation handled correctly |
| Recurrence | Preserve series and exceptions; support common rules and editing one occurrence, the series, or following occurrences; unusual rules must not be silently simplified |
| Invitations | Organize, update and cancel meetings; attendee accept/tentative/decline; changed times and cancellations propagate without duplicate invitations |
| Shared calendars | Honor read-only, write and limited-visibility access; recover cleanly if permissions change |
| Reminders | Local notifications while running, with clear Soon/Now timing and explicit dismiss-for-this-occurrence; Join opens the conference URL and acknowledges that reminder; respect notification preferences, avoid duplicates, and stop after app close |
| iCalendar URLs — after Google dogfooding | Add/remove/show/hide read-only feeds, refresh and cache locally, render recurrence/time zones; no editing or RSVP through the feed |

Read-only subscriptions connect directly to the subscribed URLs, with no intermediary service. Preserve the last valid feed if refresh fails, show freshness/error state, and reconcile removals only after a successful complete refresh. Treat private subscription URLs as secrets in logs and diagnostics.

Mail invitations and calendar events must converge on the same provider-backed event state. Avoid separately emailing an invitation when the Google Calendar operation already handles attendee notifications. Shared-calendar use does not automatically require an ACL administration UI. The combined calendar shows full permitted details across connected accounts; running-app notification preferences remain a later design choice.

Keep conference URL and physical location as separate fields. Present a clear Join action in event details/reminders using provider conference data or a recognized link from the feed; no meeting-service integration is needed. Joining/dismissing acknowledges the local reminder only, never an RSVP or a claim that the meeting was attended. Long descriptions and attendee lists expand on demand. Show current/next time and other concurrent events without mandatory modal takeover, flashing titles, repeated audio, or ambiguous close-versus-dismiss semantics. Reminder state is scoped to the account, event and occurrence, and reconciles when the meeting changes.

## Mail timeline and full calendar

The calendar timeline remains at the bottom of every Mail screen, including search, reading and composition. Under D014 it appears only in Mail, and permits day browsing with an explicit Today action. Calendar and Settings use their own available space without this strip. Retain the dedicated day/week/month/agenda calendar. See the [visual design brief](../ui-ux.md).

Calendar owns event content, occurrence identity, current/next computation, coverage and reminder/Join behavior. Mail UI owns the timeline's placement and resizing with the mail shell. Supply a bounded combined day view with explicit account/calendar identities and date/time-zone context. The timeline and full calendar use the same event state but independent viewed dates. Both use synthetic fixtures before a provider is available.

The Flight Progress v2 horizontal timeline makes event duration and overlap readable through lanes, date navigation and a current-time marker for today. It supersedes the earlier footer across all views. Full-calendar navigation preserves the mail timeline's selected day. Example times, mail statistics and static progress are not runtime facts; compute them from the relevant shared state or leave them out.

The September 12 day/week grid covers the full civil day from 00:00 through 24:00 and opens at midnight. Configurable visible hours apply to the Mail timeline only; an event outside its span still has an overflow/details route. Legacy calendar-hour preference values remain serialized for old-client compatibility, without restricting or repositioning the full-day grid.

Preserve overlaps and all-day overflow, distinguish empty from stale/unloaded, and offer event details, Join where available and a route to the full calendar. Connected accounts contribute full permitted detail even when another mailbox is selected. Respect provider free/busy and private-field restrictions in the data supplied to the grid, timeline, tooltips, search and CLI. A gap in displayed events is not guaranteed free time.

## Calendar consistency

Use one local event store for day/week/month/agenda and reminders. Keep Google series identity, exceptions, attendee state and event versions together. Map a mail invitation to its calendar event and reconcile provider updates before sending any additional scheduling email. Prevent duplicate notifications when synchronization replays changes.

Calendar subscriptions are read-only snapshots; a failed or malformed refresh does not erase the last valid events. Resolve feed removals only from a valid complete refresh, and display stale status. Do not route feed edits or RSVP to Google or SMTP as if the feed granted those capabilities.

Schedule reminders from the locally reconciled event state and invalidate them when events move, cancel or disappear. Closing the GUI stops its synchronization/reminder session; explicit independent CLI calendar/sync commands may run without the GUI. On reopening, reconcile before scheduling upcoming reminders; do not replay a burst of obsolete alarms. Scheduling horizon and running-app notification preferences remain design choices. Test daylight-saving changes, all-day boundaries, organizer/attendee updates and edits from another device as distinct acceptance cases.

Serve agenda, current/next status and calendar search from the same bounded event/occurrence views. Keep all simultaneous or overlapping events and selected calendar identities visible. Compact all-day rows expose hidden counts. Join opens the conference URL and acknowledges only the local occurrence reminder; physical location, RSVP and attendance remain distinct. Honor acknowledgement through refresh and reconcile it against rescheduled occurrences.

## Acceptance gates

- Exercise Google calendar views/queries, editing/recurrence, RSVP and permissions through the headless CLI and GUI, preserving the same event/operation state. Add feed parity in the later protocol phase.
- Feed the mail timeline and full calendar from the same combined occurrence state. Check mailbox/view switches, compact windows, day rollover, no events, overlapping/all-day events and stale/offline coverage; the timeline remains on Mail screens, is absent from Calendar/Settings and cannot imply that unloaded calendars are empty.
- Day/week/month/agenda, cached search and current/next status agree on the same event/occurrence identity. Show true overlaps, all-day hidden counts, selected calendar identities and search coverage. The pictured Day/Week/Month controls do not remove agenda or event search.
- Use Flight Progress v2 for the Phase 1 visual slice. Browse timeline days independently of a full-calendar week that excludes today, then return with Today. Exercise full permitted cross-account details, restricted free/busy events, early/late events outside the example span, simultaneous/all-day overflow and permission changes. Restricted details must not leak through alternative views or CLI output.
- Test one-occurrence, series and following-occurrence edits, exceptions, DST/all-day boundaries, organizer changes, RSVP, cancellation and remote concurrent edits without silent rule simplification or duplicate invitations.
- Recover expired Google sync tokens and changed permissions. In the later subscription phase, keep a valid cached feed after a failed refresh and remove feed events only after a complete valid refresh. Feed URLs stay out of logs; feeds grant no edit/RSVP capability.
- Join opens the conference URL while preserving physical location and RSVP; acknowledgement survives refresh for that occurrence and reconciles on rescheduling. GUI close stops its reminders; reopen reconciles before scheduling upcoming alerts. CLI-only calendar operations share event state and do not create a hidden reminder service.

## D038 recurring authoring boundary

Version four adds recurring create, common-rule series edits, occurrence/series self-RSVP and explicit following edit/cancel to the existing conditional journal. Resolve the selected scope and action before editing; series writes target the master, occurrence writes target the verified instance. Common authoring accepts one DAILY/WEEKLY/MONTHLY/YEARLY RRULE, bounded interval/count or a correctly typed UNTIL, and supported weekday/month-day/month selectors. Omission preserves recurrence; an explicit empty series rule clears it. Unsupported rules are preserved for reads and refused where rewriting or splitting would change their meaning.

Following requires explicit confirmation that later exceptions reset. It conditionally trims the original rule and, for an edit, creates a separate deterministic replacement from the selected occurrence. Preserve earlier exceptions and retained source evidence; do not migrate exceptions through a custom framework. Preserve supported fields, guest metadata, labels and attachments. An existing Google Meet becomes a fresh deterministic conference request on the replacement; normal series edits retain the existing meeting. Refuse unrepresentable provider/source semantics before the trim. Both writes use `send_updates:all`; neither acknowledgment nor reconciliation proves notification delivery.

The two steps share one operation and frozen plan. A confirmed trim with an unattempted replacement is `partial`; explicit Resume rechecks current authority and an exact fresh trimmed master before creating the replacement. An uncertain step is never automatically retried. Exact replay only returns its receipt. Retained late trim responses can strengthen that step without overwriting the replacement lease or outcome. Source versions, current membership and lifecycle fences remain authoritative. Paired native/CLI and final release evidence are required separately from focused tests.

## Open before affected behavior ships

P1-00's local boundary above resolves combined-query bounds, selected visibility and continuation behavior, timeline ranges/overflow, date/time-zone presentation, agenda/detail entry and bounded create/edit/RSVP. Native interaction and visual acceptance remain tracked independently in execution evidence. Dragging the timeline changes its displayed day; it does not imply event rescheduling. Calendar search, recurrence edit controls, reminders, live invitation handling and remote conflict recovery remain their later affected gates. Combined full permitted details and the mail-only browsable timeline are settled by D014. No CalDAV editor or shared-calendar ACL administration is required for MVP.
