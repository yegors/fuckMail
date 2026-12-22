// MailBackend's Undo window for calendar deletions, declines and moves: the
// calendars show the change at once and the write is sent when the interval ends.
// Also decides which events are visible given the held changes and the "Show
// declined" preference.
#include "MailBackend.h"
#include "CalendarLayout.h"
#include <QDateTime>
#include <QJsonArray>
#include <QTimeZone>

namespace {
// A row names its place in a recurring series in one of three shapes; reduce
// them to one selector with `series_id` and a typed `original_start`.
QVariantMap selector(const QVariantMap &event) {
    for (const auto field : {"recurring_selector", "occurrence_selector"})
        if (!event.value(field).toMap().isEmpty()) return event.value(field).toMap();
    auto key = event.value("occurrence_key").toMap();
    if (!key.isEmpty()) {
        key["series_id"] = key.value("series");
        const auto start = key.value("original_start").toString();
        if (!start.isEmpty()) key["original_start"] = event.value("all_day").toBool()
            ? QVariantMap{{"kind", "date"}, {"date", start}}
            : QVariantMap{{"kind", "zoned"}, {"instant", start}};
    }
    return key;
}
// The row without the display fields calendarPresentation() adds, so two reads
// of the same provider event compare equal whichever day segment they came from.
QVariantMap sourceIdentity(QVariantMap event) {
    for (const auto field : {"column", "columns", "lane", "date", "day_index", "start_hour", "duration_hours", "span_days", "time_display", "multi_day", "start_display", "end_display", "duration_minutes"}) event.remove(field);
    return event;
}
// Whether a queued delete, decline or move covers `event`: a single event by id, or
// for a recurring scope the exact occurrence, it and every later one
// ("following"), or the whole series.
bool matchesDeletion(const QVariantMap &request, const QVariantMap &event) {
    if (request.value("account") != event.value("account") || request.value("calendar_id") != event.value("calendar_id")) return false;
    auto recurring = request.value("recurring").toMap();
    if (recurring.isEmpty()) recurring = request.value("occurrence").toMap();
    if (recurring.isEmpty()) return request.value("event_id") == event.value("event_id");
    const auto selected = selector(event);
    if (recurring.value("series_id").toString().isEmpty() || recurring.value("series_id") != selected.value("series_id")) return false;
    const auto scope = recurring.value("scope", "occurrence").toString();
    if (scope == "series") return true;
    const auto wanted = recurring.value("original_start").toMap(), actual = selected.value("original_start").toMap();
    if (wanted.value("kind") != actual.value("kind")) return false;
    if (wanted.value("kind") == "date") {
        const auto a = QDate::fromString(actual.value("date").toString(), Qt::ISODate), b = QDate::fromString(wanted.value("date").toString(), Qt::ISODate);
        return a.isValid() && b.isValid() && (scope == "following" ? a >= b : a == b);
    }
    if (wanted.value("kind") != "zoned") return false;
    const auto a = QDateTime::fromString(actual.value("instant").toString(), Qt::ISODate), b = QDateTime::fromString(wanted.value("instant").toString(), Qt::ISODate);
    return a.isValid() && b.isValid() && (scope == "following" ? a >= b : a == b);
}
}

QVariantMap MailBackend::currentCalendarSource(const QVariantMap &event) const {
    for (const auto &value : m_events + m_todayEvents + m_calendarSearchResult.value("events").toList()) {
        const auto row = value.toMap();
        if (row.value("id") == event.value("id") && row.value("account") == event.value("account") && row.value("calendar_id") == event.value("calendar_id")) return row;
    }
    return {};
}
bool MailBackend::calendarEventHidden(const QVariantMap &event) const {
    for (const auto &pending : m_calendarDeletions) if (!pending.decline() && !pending.move() && matchesDeletion(pending.request, event)) return true;
    return false;
}
bool MailBackend::calendarEventDeclining(const QVariantMap &event) const {
    for (const auto &pending : m_calendarDeletions) if (pending.decline() && matchesDeletion(pending.request, event)) return true;
    return false;
}
QVariantList MailBackend::visibleCalendarEvents(const QVariantList &rows, bool reflow, bool filterByAccount, DeclinedRows declined) const {
    const bool currentOnly = filterByAccount && m_preferences.value("calendar_account_visibility").toString() == "current";
    const bool hideDeclined = declined == DeclinedRows::Hide || (declined == DeclinedRows::Preference && !m_preferences.value("calendar_show_declined").toBool());
    if (m_calendarDeletions.isEmpty() && !currentOnly && !hideDeclined) return rows;
    QVariantList result; bool changed = false;
    for (const auto &value : rows) {
        auto row = value.toMap();
        if ((currentOnly && row.value("account").toString() != m_account) || calendarEventHidden(row)) { changed = true; continue; }
        // A decline waiting out its Undo shows as declined already.
        if (calendarEventDeclining(row)) { row["self_response"] = "declined"; changed = true; }
        if (hideDeclined && row.value("self_response").toString() == "declined") { changed = true; continue; }
        result.append(row);
    }
    if (!changed) return rows;
    return reflow && result.size() != rows.size() ? reflowCalendarPresentation(result) : result;
}
void MailBackend::calendarDeletionVisibilityChanged() { emit eventsChanged(); emit timelineChanged(); emit calendarSearchChanged(); emit remindersChanged(); }

QString MailBackend::queueCalendarDeletion(const QVariantMap &values, const QVariantMap &event) {
    return values.value("kind") == "delete" ? queueCalendarHold(values, event) : "This is not a deletion.";
}
// Declining an invitation takes it off the calendars at once; the RSVP is
// sent after the Undo interval, so Undo leaves the earlier answer untouched.
QString MailBackend::queueCalendarDecline(const QVariantMap &values, const QVariantMap &event) {
    return values.value("kind") == "rsvp" ? queueCalendarHold(values, event) : "This is not a response.";
}
QString MailBackend::queueCalendarHold(const QVariantMap &values, const QVariantMap &event) {
    const bool decline = values.value("kind") == "rsvp", move = values.value("kind") == "edit";
    const auto account = values.value("account").toString(), calendar = values.value("calendar_id").toString();
    const auto authority = calendarOccurrenceContext(account, calendar), source = currentCalendarSource(event);
    const QString verb = decline ? "declining" : move ? "moving" : "deleting", noun = decline ? "response" : move ? "move" : "deletion";
    const bool allowed = decline ? values.value("kind") == "rsvp" && values.value("response") == "declined" : move ? event.value("can_edit") == true : values.value("kind") == "delete" && event.value("can_delete") == true;
    // The demo profile has no Google permission to check; its edits stay local.
    if ((authority.isEmpty() && !(move && m_syntheticProfile && m_connected)) || source.isEmpty() || !allowed
        || event.value("account") != account || event.value("calendar_id") != calendar || event.value("id").toString().isEmpty()
        || event.value("event_id").toString().isEmpty() || values.value("event_id") != event.value("event_id")
        || event.value("etag").toString().isEmpty() || values.value("expected_etag") != event.value("etag")
        || values.value("request_id").toString().isEmpty()) return "The event or its calendar changed. Reopen it before " + verb + ".";
    const QStringList fields = move ? QStringList{"account", "calendar_id", "event_id", "expected_etag", "kind", "request_id", "recurring", "occurrence", "fields"} : decline ? QStringList{"account", "calendar_id", "event_id", "expected_etag", "kind", "request_id", "response", "recurring"}
                                       : QStringList{"account", "calendar_id", "event_id", "expected_etag", "kind", "request_id", "recurring", "occurrence"};
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        if (!fields.contains(it.key())) return "This " + noun + " contains an unexpected field. Reopen the event.";
    const bool recurring = !values.value("recurring").toMap().isEmpty() || !values.value("occurrence").toMap().isEmpty();
    if (recurring) {
        const auto context = event.value("occurrence_ui_context").toMap();
        const auto captured = QJsonDocument::fromJson(context.value("source").toString().toUtf8()).object();
        // Overlap columns depend on what else is shown, so only the event itself is compared.
        if (QJsonObject::fromVariantMap(sourceIdentity(captured.toVariantMap())) != QJsonObject::fromVariantMap(sourceIdentity(source))
            || QJsonDocument::fromJson(context.value("authority").toString().toUtf8()).object() != QJsonObject::fromVariantMap(authority)) return "Check this recurring scope again before " + verb + ".";
        auto expected = event.value("recurring_context").toMap();
        if (!decline && expected.value("scope") == "following") expected["reset_future_exceptions"] = true;
        const auto occurrence = decline || !expected.isEmpty() ? QVariantMap{} : event.value("occurrence").toMap();
        if (values.value("recurring").toMap() != expected || values.value("occurrence").toMap() != occurrence)
            return "The recurring " + noun + " no longer matches the checked scope.";
    } else if (source.value("etag") != event.value("etag") || source.value(decline ? "can_rsvp" : move ? "can_edit" : "can_delete") != true || source.value("can_resolve_occurrence").toBool() || !source.value("recurring_selector").toMap().isEmpty()) return "The event changed. Reopen it before " + verb + ".";
    if (!matchesDeletion(values, source)) return "This " + noun + " does not match the selected event.";
    for (const auto &pending : m_calendarDeletions)
        if (matchesDeletion(pending.request, source) || matchesDeletion(values, pending.source)) return "A change is already pending for this event or series.";
    if (m_calendarDeletions.size() >= 8) return "Wait for a pending change before changing another event.";
    const auto key = account + '\n' + values.value("request_id").toString();
    CalendarDeletion pending; pending.request = values; pending.source = source; pending.authority = authority; pending.deadline = m_actionClock.elapsed() + m_calendarUndoMs;
    m_calendarDeletions.insert(key, pending);
    if (move) return {};
    const auto scope = values.value("recurring").toMap().value("scope", values.contains("occurrence") ? "occurrence" : "").toString();
    const auto text = decline ? "Declined “"
        : scope == "series" ? "Deleting series “" : scope == "following" ? "Deleting following events for “" : scope == "occurrence" ? "Removing this occurrence of “" : "Deleting “";
    showActionToast(text + source.value("title", "event").toString() + "”", "undo_calendar_delete", {{"key", key}}, m_calendarUndoMs);
    calendarDeletionVisibilityChanged();
    return {};
}
void MailBackend::undoCalendarDeletion(const QString &key) {
    if (!m_calendarDeletions.contains(key) || m_calendarDeletions[key].dispatched || m_actionClock.elapsed() >= m_calendarDeletions[key].deadline) return;
    const auto pending = m_calendarDeletions.take(key);
    calendarDeletionVisibilityChanged();
    showActionToast(pending.decline() ? "Decline undone" : pending.move() ? "Move undone" : "Deletion undone", {}, {}, 2800, true);
}
QVariantMap MailBackend::calendarShift(const QVariantMap &event, int days, int startMinutes, int endMinutes) const {
    return shiftedCalendarTimes(event, days, startMinutes, endMinutes, QTimeZone(m_preferences.value("calendar_display_time_zone").toString().toUtf8()));
}
// Google takes the times alone. The demo profile's local edit replaces every
// field, so it gets the others back as they were.
QVariantMap MailBackend::heldCalendarFields(const QVariantMap &event, const QVariantMap &times) const {
    auto fields = times;
    if (!m_syntheticProfile) return fields;
    for (const auto field : {"title", "location", "description", "conference_url"}) fields[field] = event.value(field).toString();
    QVariantList guests;
    for (const auto &guest : event.value("attendees").toList()) guests.append(guest.toMap().value("email"));
    fields["attendees"] = guests;
    return fields;
}
// Moving or resizing by dragging shows at once; the edit is sent after the Undo
// interval. Dragging again before then changes the same held move.
QString MailBackend::moveCalendarEvent(const QVariantMap &event, int days, int startMinutes, int endMinutes) {
    const auto refuse = [this](const QString &message) { showActionToast(message, {}, {}, 6000, true); return message; };
    const QString missing = "That time doesn't exist on that day, because the clocks change.";
    QString held;
    for (auto it = m_calendarDeletions.cbegin(); it != m_calendarDeletions.cend(); ++it)
        if (it->move() && it->source.value("id") == event.value("id") && it->source.value("account") == event.value("account")
            && it->source.value("calendar_id") == event.value("calendar_id")) held = it.key();
    const auto requestId = mutation()["request_id"].toString();
    if (!held.isEmpty()) {
        auto pending = m_calendarDeletions.value(held);
        if (pending.dispatched || pending.wide() || m_actionClock.elapsed() >= pending.deadline) return refuse("The last move is still being saved. Try again in a moment.");
        const auto times = calendarShift(event, days, startMinutes, endMinutes);
        if (times.isEmpty()) return refuse(missing);
        const auto same = [&](const char *field) {
            const auto now = times.value(field).toString(), before = pending.source.value(field).toString();
            return now == before || (!times.value("all_day").toBool() && QDateTime::fromString(now, Qt::ISODate) == QDateTime::fromString(before, Qt::ISODate));
        };
        // Dragged back to where it was: nothing to send.
        if (same("start") && same("end")) {
            if (m_actionToast.value("key") == held) m_actionToast = {};
            undoCalendarDeletion(held); return {};
        }
        m_calendarDeletions.remove(held);
        pending.request["fields"] = heldCalendarFields(pending.source, times); pending.request["request_id"] = requestId;
        pending.deadline = m_actionClock.elapsed() + m_calendarUndoMs;
        held = pending.request.value("account").toString() + '\n' + requestId;
        m_calendarDeletions.insert(held, pending);
    } else {
        auto recurring = event.value("recurring_context").toMap();
        const auto scope = recurring.value("scope").toString();
        const bool wide = scope == "series" || scope == "following";
        const QTimeZone own(event.value("time_zone").toString().toUtf8());
        // A series keeps its own clock, whatever zone the calendar shows.
        const auto times = wide && own.isValid() ? shiftedCalendarTimes(event, days, startMinutes, endMinutes, own) : calendarShift(event, days, startMinutes, endMinutes);
        if (times.isEmpty()) return refuse(missing);
        // The repeat rule names the days, so a series only changes its time.
        if (wide && (days != 0 || times.value("start").toString().left(10) != event.value("start").toString().left(10)))
            return refuse("Moving a series to another day needs its repeat rule changed. Edit the event instead.");
        if (scope == "following") recurring["reset_future_exceptions"] = true;
        QVariantMap request{{"account", event.value("account")}, {"calendar_id", event.value("calendar_id")}, {"event_id", event.value("event_id")},
            {"expected_etag", event.value("etag")}, {"kind", "edit"}, {"fields", heldCalendarFields(event, times)}, {"request_id", requestId}};
        if (!recurring.isEmpty()) request["recurring"] = recurring;
        else if (!event.value("occurrence").toMap().isEmpty()) request["occurrence"] = event.value("occurrence");
        const auto error = queueCalendarHold(request, event);
        if (!error.isEmpty()) return refuse(error);
        held = event.value("account").toString() + '\n' + requestId;
        m_calendarDeletions[held].startMinutes = startMinutes; m_calendarDeletions[held].endMinutes = endMinutes;
    }
    showActionToast(calendarMoveText(m_calendarDeletions.value(held)), "undo_calendar_delete", {{"key", held}}, m_calendarUndoMs);
    calendarDeletionVisibilityChanged();
    return {};
}
QString MailBackend::calendarMoveText(const CalendarDeletion &pending) const {
    const auto fields = pending.request.value("fields").toMap();
    const auto scope = pending.request.value("recurring").toMap().value("scope").toString();
    const auto name = QString(scope == "series" ? "series " : scope == "following" ? "this and following " : "") + "“" + pending.source.value("title", "event").toString() + "”";
    if (fields.value("all_day").toBool()) return "Moved " + name + " to " + QDate::fromString(fields.value("start").toString(), Qt::ISODate).toString("ddd d MMM");
    const QTimeZone zone(m_preferences.value("calendar_display_time_zone").toString().toUtf8());
    const auto at = [&](const QVariant &value) { return QDateTime::fromString(value.toString(), Qt::ISODate).toTimeZone(zone); };
    // A series' own first date means nothing here; its time does.
    const auto start = at(fields.value("start")), end = at(fields.value("end"));
    if (pending.startMinutes != pending.endMinutes || at(pending.source.value("start")).secsTo(at(pending.source.value("end"))) != start.secsTo(end))
        return "Changed " + name + " to " + start.toString("HH:mm") + " – " + end.toString("HH:mm");
    return "Moved " + name + " to " + start.toString(pending.wide() ? "HH:mm" : "ddd d MMM, HH:mm");
}
// Rows with the held moves applied, laid out for `days` days starting at `from`.
QVariantList MailBackend::movedCalendarRows(const QVariantList &rows, const QString &from, int days) const {
    QList<const CalendarDeletion *> moves;
    for (const auto &pending : m_calendarDeletions) if (pending.move()) moves.append(&pending);
    if (moves.isEmpty()) return rows;
    const auto place = [](const CalendarDeletion &move, const QVariantMap &event, const QVariantMap &times) {
        auto row = sourceIdentity(event);
        for (const auto field : {"start", "end"}) row[field] = times.value(field);
        // Its Google version is about to change, so nothing else can edit it yet.
        for (const auto field : {"can_edit", "can_delete", "can_rsvp", "can_resolve_occurrence"}) row[field] = false;
        row["recurring_scopes"] = QVariantMap{};
        row["move_pending"] = true; row["move_adjustable"] = !move.dispatched && !move.wide();
        return QJsonObject::fromVariantMap(row);
    };
    QVariantList kept; QJsonArray moved; QSet<QString> shifted;
    for (const auto &value : rows) {
        const auto row = value.toMap();
        const auto covering = std::find_if(moves.cbegin(), moves.cend(), [&](const auto *move) { return matchesDeletion(move->request, row); });
        if (covering == moves.cend()) { kept.append(value); continue; }
        const auto &move = **covering;
        if (!move.wide()) continue;
        // A changed exception, or the refreshed series, already has its own time.
        const auto times = row.value("etag") != move.source.value("etag") ? QVariantMap{}
            : shiftedCalendarTimes(row, 0, move.startMinutes, move.endMinutes, QTimeZone(row.value("time_zone").toString().toUtf8()));
        if (times.isEmpty()) { kept.append(value); continue; }
        const auto id = row.value("id").toString();
        if (shifted.contains(id)) continue;
        shifted.insert(id); moved.append(place(move, row, times));
    }
    for (const auto *move : moves) if (!move->wide()) moved.append(place(*move, move->source, move->request.value("fields").toMap()));
    const QTimeZone zone(m_preferences.value("calendar_display_time_zone").toString().toUtf8());
    return reflowCalendarPresentation(kept + calendarPresentation(moved, QDate::fromString(from, Qt::ISODate), days, zone));
}
// Whether what was read back already carries the move: its version is newer.
bool MailBackend::calendarMoveShown(const CalendarDeletion &pending) const {
    for (const auto &value : m_events + m_todayEvents) {
        const auto row = value.toMap();
        if (matchesDeletion(pending.request, row) && row.value("etag") != pending.source.value("etag")) return true;
    }
    return false;
}
void MailBackend::cancelQueuedCalendarDeletions() {
    bool changed = false;
    for (const auto &key : m_calendarDeletions.keys()) if (!m_calendarDeletions[key].dispatched) {
        m_calendarDeletions.remove(key); changed = true;
        if (m_actionToast.value("action") == "undo_calendar_delete" && m_actionToast.value("key") == key) { m_actionToast = {}; emit actionToastChanged(); }
    }
    if (changed) calendarDeletionVisibilityChanged();
}
void MailBackend::advanceCalendarDeletions() {
    for (const auto &key : m_calendarDeletions.keys()) {
        const auto pending = m_calendarDeletions.value(key);
        if (pending.confirmed) {
            // Google accepted the decline or move; drop the hold once the
            // refreshed event (or a declined one's absence) shows it, or after a minute.
            const auto current = currentCalendarSource(pending.source);
            const bool shown = pending.move() ? calendarMoveShown(pending) : current.isEmpty() || sourceIdentity(current) != sourceIdentity(pending.source);
            if (shown || m_actionClock.elapsed() >= pending.deadline) {
                m_calendarDeletions.remove(key); calendarDeletionVisibilityChanged();
            }
            continue;
        }
        if (pending.dispatched) continue;
        // The write was prepared against a specific etag and calendar
        // permission. If either moved during the Undo window, cancel rather
        // than send a stale write.
        const auto current = currentCalendarSource(pending.source);
        if (pending.authority != calendarOccurrenceContext(pending.request.value("account").toString(), pending.request.value("calendar_id").toString())
            || (!current.isEmpty() && sourceIdentity(current) != sourceIdentity(pending.source))) {
            m_calendarDeletions.remove(key); calendarDeletionVisibilityChanged();
            if (m_actionToast.value("key") == key) { m_actionToast = {}; emit actionToastChanged(); }
            showActionToast(pending.decline() ? "Decline cancelled because the event or calendar changed." : pending.move() ? "Move cancelled because the event or calendar changed." : "Deletion cancelled because the event or calendar changed.", {}, {}, 2800, true);
        } else if (m_actionClock.elapsed() >= pending.deadline) {
            m_calendarDeletions[key].dispatched = true;
            calendarWrite(pending.request);
        }
    }
}
void MailBackend::finishQueuedCalendarDeletion(const QString &account, const QString &id, bool confirmed, const QString &message) {
    const auto key = account + '\n' + id;
    if (!m_calendarDeletions.contains(key)) return;
    if (confirmed && (m_calendarDeletions[key].decline() || m_calendarDeletions[key].move())) {
        auto &pending = m_calendarDeletions[key];
        pending.confirmed = true; pending.deadline = m_actionClock.elapsed() + 60000;
        m_actionTimer.start();
        return;
    }
    const auto pending = m_calendarDeletions.take(key);
    if (confirmed) showActionToast("Deleted “" + pending.source.value("title", "event").toString() + "”", {}, {}, 2800, true);
    else {
        calendarDeletionVisibilityChanged();
        showActionToast((pending.decline() ? "Decline needs attention. " : pending.move() ? "Move needs attention. " : "Deletion needs attention. ") + message, "calendar_activity", {}, 6000, true);
    }
}
