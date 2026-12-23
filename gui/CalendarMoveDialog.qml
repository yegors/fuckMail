// Asks before a dragged event is saved, when dropping it alone does not say
// enough: which part of a repeating event moves, and that its guests get email.
// Used by CalendarView; hands the answer to backend.moveCalendarEvent().
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

FmDialog {
    id: dialog
    objectName: "calendarMoveDialog"
    property var event: ({})
    property var shift: ({days: 0, start: 0, end: 0})
    property string when: ""
    property string scope: ""
    property string feedback: ""
    readonly property bool live: !backend.syntheticProfile
    readonly property bool resizing: shift.start !== shift.end
    readonly property var scopes: ["occurrence", "following", "series"].filter(function(scope) { return ((dialog.event.recurring_scopes || {}).edit || []).indexOf(scope) >= 0 })
    readonly property bool repeating: scopes.length > 0 || (!event.can_edit && event.can_resolve_occurrence === true)
    readonly property int guests: live ? (event.attendees || []).filter(function(person) { return !person.self && !person.resource }).length : 0
    readonly property bool guestsUnknown: live && event.attendee_edit_reason === "incomplete_attendees"
    readonly property bool needed: repeating || guests > 0 || guestsUnknown
    // The repeat rule names the days, so the series itself only changes its time.
    readonly property bool dayChanges: shift.days !== 0
    function allowed(value) { return value === "occurrence" || !dayChanges }
    function show(moved, by, text) {
        event = moved; shift = by; when = text; feedback = ""
        scope = scopes.length ? "occurrence" : ""
        open()
    }
    function confirm() {
        if (!visible || occurrenceRead.busy) return
        if (!repeating) { apply(event); return }
        feedback = ""
        occurrenceRead.read()
    }
    function apply(checked) {
        const by = shift
        close()
        backend.moveCalendarEvent(checked, by.days, by.start, by.end)
    }
    CalendarOccurrenceRead {
        id: occurrenceRead
        selection: dialog.event; active: dialog.visible; scope: dialog.scope; action: "edit"
        onResolved: function(event) { dialog.apply(event) }
        onFailed: function(message) { dialog.feedback = message }
    }
    title: (repeating ? resizing ? "Change repeating event" : "Move repeating event" : resizing ? "Change event" : "Move event") + "?"
    contentItem: ColumnLayout {
        property bool blocksWorkspaceShortcuts: true
        spacing: 10
        component Note: Text {
            Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText
            color: Theme.inkAlpha(.6); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(12)
        }
        Note { objectName: "calendarMoveSummary"; text: "“" + (dialog.event.title || "Untitled event") + "” to " + dialog.when + "."; color: Theme.inkAlpha(.8) }
        ColumnLayout {
            visible: dialog.scopes.length > 0; Layout.fillWidth: true; spacing: 2
            Repeater {
                model: dialog.scopes
                FmButton {
                    required property string modelData
                    objectName: "calendarMoveScope-" + modelData
                    Layout.fillWidth: true; textAlignment: Text.AlignLeft; implicitHeight: 32
                    text: ({occurrence: "This occurrence", following: "This and following", series: "Entire series"})[modelData]
                    selected: dialog.scope === modelData; iconName: selected ? "check" : ""; iconSize: 12; iconTrailing: true
                    enabled: dialog.allowed(modelData) && !occurrenceRead.busy
                    Accessible.role: Accessible.RadioButton; Accessible.checked: selected
                    onClicked: dialog.scope = modelData
                }
            }
        }
        Note { visible: dialog.repeating && !dialog.scopes.length; text: "Only this occurrence changes." }
        Note { objectName: "calendarMoveDayNote"; visible: dialog.scopes.length > 1 && dialog.dayChanges; text: "To move the series to other days, change its repeat rule in Edit." }
        Note { visible: dialog.scope === "following"; text: "Google resets exceptions from this occurrence onward. If this event uses Google Meet, the replacement series gets a new meeting." }
        Note {
            objectName: "calendarMoveGuests"; visible: dialog.guests > 0 || dialog.guestsUnknown; color: Theme.accent
            text: "Google will email " + (dialog.guestsUnknown ? "the guests" : dialog.guests === 1 ? "1 guest" : dialog.guests + " guests") + " about this change."
        }
        Note { objectName: "calendarMoveFeedback"; visible: text.length > 0; text: occurrenceRead.busy ? "Checking the event on Google…" : dialog.feedback; color: Theme.accent }
    }
    footer: FmDialogFooter {
        FmDialogFooter.Button { objectName: "calendarMoveCancel"; text: "Cancel"; onClicked: dialog.close() }
        FmDialogFooter.Button { objectName: "calendarMoveConfirm"; primary: true; text: dialog.resizing ? "Change" : "Move"; enabled: !occurrenceRead.busy && backend.connected; onClicked: dialog.confirm() }
    }
    Shortcut { sequences: ["Return", "Enter"]; enabled: dialog.visible && !occurrenceRead.busy && backend.connected; onActivated: dialog.confirm() }
}
