// Calendar grid layout: splits events at midnight in the display zone, clips
// them to the visible days, and assigns overlap columns and all-day lanes.
#include "CalendarLayout.h"
#include <QDateTime>
#include <QJsonObject>
#include <algorithm>
#include <vector>

namespace {
double hour(const QTime &time) { return time.hour() + time.minute() / 60.0 + time.second() / 3600.0; }
struct Segment { QVariantMap event; int day; double start, end; };
QVariantList layoutSegments(std::vector<Segment> &timed, std::vector<Segment> &allDay) {
    // At equal starts the longer segment sorts first, so it takes the leftmost
    // column or top lane; the id tie-break keeps the layout stable between refreshes.
    auto order = [](const Segment &a, const Segment &b) {
        if (a.day != b.day) return a.day < b.day;
        if (a.start != b.start) return a.start < b.start;
        if (a.end != b.end) return a.end > b.end;
        return a.event["id"].toString() < b.event["id"].toString();
    };
    std::sort(timed.begin(), timed.end(), order);
    // A connected overlap group shares its peak column count. Touching ends do not overlap.
    for (size_t begin = 0; begin < timed.size();) {
        size_t stop = begin + 1;
        double groupEnd = timed[begin].end;
        while (stop < timed.size() && timed[stop].day == timed[begin].day && timed[stop].start < groupEnd) {
            groupEnd = std::max(groupEnd, timed[stop].end); ++stop;
        }
        // Greedy interval colouring: reuse the first column whose last event
        // has ended, else open a new one.
        std::vector<double> ends;
        for (size_t index = begin; index < stop; ++index) {
            auto free = std::find_if(ends.begin(), ends.end(), [&](double end) { return end <= timed[index].start; });
            const auto column = static_cast<int>(std::distance(ends.begin(), free));
            if (free == ends.end()) ends.push_back(timed[index].end); else *free = timed[index].end;
            timed[index].event["column"] = column;
        }
        for (size_t index = begin; index < stop; ++index) timed[index].event["columns"] = int(ends.size());
        begin = stop;
    }
    // All-day rows are placed in day units across the whole range, so a
    // multi-day row keeps one lane for its full span.
    std::sort(allDay.begin(), allDay.end(), order);
    std::vector<double> laneEnds;
    for (auto &segment : allDay) {
        auto free = std::find_if(laneEnds.begin(), laneEnds.end(), [&](double end) { return end <= segment.start; });
        segment.event["lane"] = int(std::distance(laneEnds.begin(), free));
        if (free == laneEnds.end()) laneEnds.push_back(segment.end); else *free = segment.end;
    }
    QVariantList result;
    for (auto &segment : allDay) result.append(segment.event);
    for (auto &segment : timed) result.append(segment.event);
    return result;
}
}

QVariantList calendarPresentation(const QJsonArray &events, QDate first, int days, const QTimeZone &zone) {
    // 42 days is the largest range any view asks for: the six-week month grid
    // and the agenda window.
    if (!first.isValid() || days < 1 || days > 42 || !zone.isValid()) return {};
    const auto last = first.addDays(days);
    // Civil day boundaries are shared by every timed event in the range.
    std::vector<QDateTime> bounds;
    bounds.reserve(days + 1);
    for (int day = 0; day <= days; ++day) bounds.push_back(first.addDays(day).startOfDay(zone));
    std::vector<Segment> timed, allDay;
    for (const auto &entry : events) {
        // Reject rows outside the range before building their display map.
        const auto object = entry.toObject();
        if (object["all_day"].toBool()) {
            const auto start = QDate::fromString(object["start"].toString(), Qt::ISODate);
            const auto end = QDate::fromString(object["end"].toString(), Qt::ISODate);
            if (!start.isValid() || !end.isValid() || end <= start || start >= last || end <= first) continue;
            auto event = object.toVariantMap();
            const auto clipped = std::max(start, first), clippedEnd = std::min(end, last);
            const int day = static_cast<int>(first.daysTo(clipped));
            event["date"] = clipped.toString(Qt::ISODate);
            event["day_index"] = day;
            event["span_days"] = clipped.daysTo(clippedEnd);
            event["start_hour"] = 0.0; event["duration_hours"] = 24.0;
            event["time_display"] = "All day";
            event["multi_day"] = start.daysTo(end) > 1;
            event["start_display"] = start.toString("ddd d MMM") + " · all day";
            event["end_display"] = end.addDays(-1).toString("ddd d MMM") + " (inclusive)";
            allDay.push_back({event, day, double(day), double(first.daysTo(clippedEnd))});
            continue;
        }
        const auto start = QDateTime::fromString(object["start"].toString(), Qt::ISODate).toTimeZone(zone);
        const auto end = QDateTime::fromString(object["end"].toString(), Qt::ISODate).toTimeZone(zone);
        if (!start.isValid() || !end.isValid() || end <= start) continue;
        if (bounds.front().isValid() && bounds.back().isValid() && (end <= bounds.front() || start >= bounds.back())) continue;
        auto event = object.toVariantMap();
        // Across a DST change the same wall time can mean two instants; add
        // the zone abbreviation to the labels only in that case.
        const bool offsetChanges = start.offsetFromUtc() != end.offsetFromUtc();
        event["multi_day"] = start.date() != end.date();
        event["duration_minutes"] = start.secsTo(end) / 60;
        event["start_display"] = start.toString(offsetChanges ? "ddd d MMM, HH:mm t" : "ddd d MMM, HH:mm");
        event["end_display"] = end.toString(start.date() == end.date() ? (offsetChanges ? "HH:mm t" : "HH:mm") : (offsetChanges ? "ddd d MMM, HH:mm t" : "ddd d MMM, HH:mm"));
        for (int day = 0; day < days; ++day) {
            const auto &dayStart = bounds[day], &dayEnd = bounds[day + 1];
            if (!dayStart.isValid() || !dayEnd.isValid() || start >= dayEnd || end <= dayStart) continue;
            const auto date = first.addDays(day);
            const auto clipped = std::max(start, dayStart), clippedEnd = std::min(end, dayEnd);
            const double fromHour = hour(clipped.time());
            // Civil day columns have 24 display hours, even across an offset change.
            const double toHour = clippedEnd == dayEnd ? 24.0 : hour(clippedEnd.time());
            const double visibleEnd = std::min(24.0, std::max(fromHour + 0.25, toHour));
            auto segment = event;
            segment["date"] = date.toString(Qt::ISODate);
            segment["day_index"] = day;
            segment["start_hour"] = fromHour;
            segment["duration_hours"] = visibleEnd - fromHour;
            segment["time_display"] = clipped == start ? start.toString("HH:mm") : QStringLiteral("Continued");
            timed.push_back({segment, day, fromHour, visibleEnd});
        }
    }
    return layoutSegments(timed, allDay);
}

QVariantList reflowCalendarPresentation(const QVariantList &events) {
    std::vector<Segment> timed, allDay;
    for (const auto &value : events) {
        const auto row = value.toMap();
        const auto day = row.value("day_index").toInt();
        if (row.value("all_day").toBool()) allDay.push_back({row, day, double(day), double(day + row.value("span_days", 1).toInt())});
        else {
            const auto start = row.value("start_hour").toDouble();
            timed.push_back({row, day, start, start + row.value("duration_hours").toDouble()});
        }
    }
    return layoutSegments(timed, allDay);
}

QVariantMap shiftedCalendarTimes(const QVariantMap &event, int days, int startMinutes, int endMinutes, const QTimeZone &zone) {
    const auto startText = event.value("start").toString(), endText = event.value("end").toString();
    const auto zoneName = event.value("time_zone").toString();
    if (event.value("all_day").toBool()) {
        const auto start = QDate::fromString(startText, Qt::ISODate).addDays(days), end = QDate::fromString(endText, Qt::ISODate).addDays(days);
        if (!start.isValid() || !end.isValid() || end <= start) return {};
        return {{"start", start.toString(Qt::ISODate)}, {"end", end.toString(Qt::ISODate)}, {"all_day", true}, {"time_zone", zoneName.isEmpty() ? QString::fromUtf8(zone.id()) : zoneName}};
    }
    const auto start = QDateTime::fromString(startText, Qt::ISODate), end = QDateTime::fromString(endText, Qt::ISODate);
    const QTimeZone own(zoneName.toUtf8());
    if (!start.isValid() || !end.isValid() || !zone.isValid()) return {};
    // Count on the clock face, then find that wall time in the zone.
    const auto shifted = [&](const QDateTime &value, int minutes) {
        const auto local = value.toTimeZone(zone);
        const auto wall = QDateTime(local.date(), local.time(), QTimeZone::UTC).addDays(days).addSecs(qint64(minutes) * 60);
        const QDateTime result(wall.date(), wall.time(), zone);
        return result.isValid() && result.date() == wall.date() && result.time() == wall.time() ? result : QDateTime();
    };
    const bool startStays = days == 0 && startMinutes == 0, endStays = days == 0 && endMinutes == 0;
    const auto newStart = startStays ? start : shifted(start, startMinutes);
    if (!newStart.isValid()) return {};
    const auto newEnd = endStays ? end : startMinutes == endMinutes ? newStart.addSecs(start.secsTo(end)) : shifted(end, endMinutes);
    if (!newEnd.isValid() || newEnd <= newStart) return {};
    const auto text = [&](const QDateTime &value) { return value.toTimeZone(own.isValid() ? own : zone).toString(Qt::ISODate); };
    return {{"start", startStays ? startText : text(newStart)}, {"end", endStays ? endText : text(newEnd)}, {"all_day", false},
        {"time_zone", own.isValid() ? zoneName : QString::fromUtf8(zone.id())}};
}
