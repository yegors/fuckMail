// Opens an email attached to a message over the reader: show(account, attachment,
// from) reads it through backend.requestAttachedMessage(). Emails inside it open
// in the same sheet, with a way back.
//
// Whoever attached the file could have written any sender, date or text in it.
// So the sheet always shows the full address and says none of it can be
// checked, looks up no sender picture, never loads images by itself, and
// offers no reply, invitation or unsubscribe action.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Effects

Popup {
    id: viewer
    objectName: "attachedEmailViewer"
    // MailView: how it writes times and prepares, opens and describes links.
    property Item reader: null
    property string account: ""
    // The emails opened one inside another, outermost first: {attachment,
    // from, email, html, scroll}.
    property var trail: []
    readonly property var current: trail.length ? trail[trail.length - 1] : ({})
    readonly property var attachment: current.attachment || ({})
    readonly property var email: current.email || null
    property string ticket: ""
    property string error: ""
    property string saveTicket: ""
    // HTML is asked for each time, like a sender's first HTML mail; one with
    // no text of its own opens as HTML.
    readonly property bool canChoose: !!email && email.has_html && !!email.body_text
    readonly property bool htmlMode: !!email && email.has_html && (!!current.html || !email.body_text)
    readonly property bool htmlShown: htmlMode && !!htmlBody.item && !htmlBody.item.failed
    readonly property var rows: email && email.body_text ? backend.historyBody(email.body_text, []) : []
    readonly property var files: email ? email.attachments || [] : []
    readonly property var people: email ? (email.metadata || []).filter(function(row) {
        return row.people.length > 0 && !(row.label === "Reply to" && row.people.every(function(person) { return person.email.toLowerCase() === String(email.sender_email || "").toLowerCase() }))
    }) : []
    // Where Main shows its toast while the sheet covers the window's own.
    readonly property Item toastHost: opened ? toastLayer : null
    signal mediaRequested(var items, var attachment)
    signal linkHovered(string href, rect box)
    signal linkExited()

    // `from` names the message or email the file is attached to.
    function show(accountId, file, from) {
        account = accountId; trail = []
        push(file, from)
        open()
    }
    function push(file, from) {
        remember()
        trail = trail.concat([{attachment: file, from: from || "", email: null, html: false, scroll: 0}])
        load()
    }
    function back() {
        if (trail.length < 2) { close(); return }
        trail = trail.slice(0, -1)
        ticket = ""; error = ""
        if (email) restoreScroll.restart()
        else load()
    }
    function change(values) { trail = trail.slice(0, -1).concat([Object.assign({}, current, values)]) }
    function remember() { if (trail.length) change({scroll: page.contentY}) }
    function load() {
        error = ""; page.contentY = 0
        ticket = attachment.id ? backend.requestAttachedMessage(account, attachment.id) : ""
    }
    function save() { if (!saveTicket) saveTicket = backend.downloadAttachment(account, attachment.id, attachment.name || "Attached email.eml") }
    function address(person) { return person.name ? person.name + " <" + person.email + ">" : person.email }
    function isRemote(id) { return String(id || "").indexOf("remote-att:") === 0 }
    function scrollBy(distance) { page.contentY = Math.max(0, Math.min(page.contentY + distance, Math.max(0, page.contentHeight - page.height))) }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(820, parent ? parent.width - 48 : 820)
    // Room to read at once, so the sheet doesn't grow as the email arrives.
    height: Math.min(860, parent ? parent.height - 48 : 860)
    modal: true; focus: true; padding: 0
    // Esc goes back one email first; see Keys below.
    closePolicy: Popup.CloseOnPressOutside
    onClosed: { ticket = ""; saveTicket = ""; error = ""; trail = []; linkExited() }
    enter: Transition { ParallelAnimation { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.ms(Theme.baseMs); easing.type: Theme.enterEasing } NumberAnimation { property: "scale"; from: .98; to: 1; duration: Theme.ms(Theme.baseMs); easing.type: Theme.enterEasing } } }
    Overlay.modal: Rectangle { color: Theme.shadowAlpha(0.45); opacity: viewer.opacity }
    background: Rectangle {
        radius: 10; color: Theme.bg2; border.color: Theme.line2
        layer.enabled: GraphicsInfo.api !== GraphicsInfo.Software
        layer.effect: MultiEffect { shadowEnabled: true; shadowColor: Theme.shadowAlpha(.6); shadowBlur: 1; shadowVerticalOffset: 24 }
    }
    Timer { id: restoreScroll; interval: 0; onTriggered: page.contentY = Math.min(viewer.current.scroll || 0, Math.max(0, page.contentHeight - page.height)) }
    Connections {
        target: backend
        function onAccountChanged() { viewer.close() }
        function onAttachedMessageReady(request, value, ok) {
            if (request !== viewer.ticket) return
            viewer.ticket = ""
            if (ok) viewer.change({email: value})
            else viewer.error = value.message || "This email could not be read."
        }
        function onAttachmentSaved(request, problem) { if (request === viewer.saveTicket) viewer.saveTicket = "" }
    }
    contentItem: Item {
        id: sheet
        property bool blocksWorkspaceShortcuts: true
        focus: true
        Keys.onPressed: function(event) {
            if (event.key === Qt.Key_Escape) viewer.back()
            else if (event.key === Qt.Key_Down) viewer.scrollBy(60)
            else if (event.key === Qt.Key_Up) viewer.scrollBy(-60)
            else if (event.key === Qt.Key_PageDown || (event.key === Qt.Key_Space && !(event.modifiers & Qt.ShiftModifier))) viewer.scrollBy(page.height * .9)
            else if (event.key === Qt.Key_PageUp || event.key === Qt.Key_Space) viewer.scrollBy(-page.height * .9)
            else if (event.key === Qt.Key_Home) viewer.scrollBy(-page.contentHeight)
            else if (event.key === Qt.Key_End) viewer.scrollBy(page.contentHeight)
            else return
            event.accepted = true
        }
        RowLayout {
            id: bar
            x: 14; width: parent.width - 24; height: 48; spacing: 8
            FmButton {
                objectName: "attachedEmailBack"
                visible: viewer.trail.length > 1; iconName: "previous"; iconSize: 12; implicitWidth: 28; implicitHeight: 28
                tip: "Back · Esc"; Accessible.name: "Back to the email this one is attached to"
                onClicked: viewer.back()
            }
            FmIcon { visible: viewer.trail.length < 2; name: "mail"; size: 14; color: Theme.inkAlpha(.45); Layout.leftMargin: 8 }
            Text {
                objectName: "attachedEmailFrom"
                Layout.fillWidth: true; elide: Text.ElideRight; textFormat: Text.PlainText
                text: viewer.current.from ? "Attached to “" + Theme.oneLine(viewer.current.from) + "”" : "Attached email"
                color: Theme.inkAlpha(.55); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(12)
            }
            MessageHeaderButton {
                objectName: "attachedEmailFormat"
                visible: viewer.canChoose; text: viewer.htmlMode ? "Plain text" : "HTML"
                tip: viewer.htmlMode ? "Show as plain text" : "Show with its own formatting"
                onClicked: viewer.change({html: !viewer.htmlMode})
            }
            MessageHeaderButton { objectName: "attachedEmailSave"; iconName: "download"; iconSize: 13; enabled: !viewer.saveTicket; tip: "Download"; Accessible.name: "Download this email"; onClicked: viewer.save() }
            MessageHeaderButton { objectName: "attachedEmailClose"; iconName: "close"; iconSize: 13; tip: viewer.trail.length > 1 ? "Close" : "Close · Esc"; Accessible.name: "Close"; onClicked: viewer.close() }
        }
        Rectangle { y: bar.height; width: parent.width; height: Theme.ruleWidth; color: Theme.line }
        ColumnLayout {
            id: message
            visible: !viewer.email
            anchors.centerIn: page; width: Math.min(page.width - 64, 380); spacing: 14
            Text {
                objectName: "attachedEmailStatus"
                Layout.fillWidth: true; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; textFormat: Text.PlainText
                text: viewer.error || (viewer.ticket ? "Opening…" : "")
                color: Theme.inkAlpha(.6); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(13)
            }
            FmButton { objectName: "attachedEmailSaveInstead"; visible: !!viewer.error; Layout.alignment: Qt.AlignHCenter; text: "Download"; outlined: true; enabled: !viewer.saveTicket; onClicked: viewer.save() }
        }
        Flickable {
            id: page
            objectName: "attachedEmailPage"
            anchors { left: parent.left; right: parent.right; top: bar.bottom; bottom: parent.bottom; topMargin: 1; bottomMargin: 8 }
            clip: true; contentWidth: width; contentHeight: content.implicitHeight + 52
            boundsBehavior: Flickable.StopAtBounds; visible: !!viewer.email
            ScrollBar.vertical: FmScrollBar {}
            ColumnLayout {
                id: content
                x: 28; y: 22; width: page.width - 56; spacing: 0
                TextEdit {
                    objectName: "attachedEmailSubject"
                    Layout.fillWidth: true; readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText
                    text: viewer.email ? Theme.oneLine(viewer.email.subject) || "(No subject)" : ""
                    color: Theme.text; selectionColor: Theme.selection; selectedTextColor: Theme.selectedText
                    font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(18); font.weight: Font.Medium
                    ContextMenu.menu: null
                    TextMenuHandler {}
                }
                RowLayout {
                    Layout.fillWidth: true; Layout.topMargin: 14; spacing: 12
                    // The address beside the name, never the name alone.
                    TextEdit {
                        objectName: "attachedEmailSender"
                        Layout.fillWidth: true; readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap; textFormat: TextEdit.PlainText
                        text: !viewer.email ? "" : !viewer.email.sender_email ? viewer.email.sender_name || "(No sender)"
                            : Theme.oneLine(viewer.address({name: viewer.email.sender_name, email: viewer.email.sender_email}))
                        color: Theme.text; selectionColor: Theme.selection; selectedTextColor: Theme.selectedText
                        font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(13)
                        ContextMenu.menu: null
                        TextMenuHandler {}
                    }
                    Text {
                        objectName: "attachedEmailDate"
                        Layout.alignment: Qt.AlignTop
                        text: viewer.email && viewer.email.sent_at && viewer.reader ? viewer.reader.fullTime(viewer.email.sent_at) : ""
                        color: Theme.inkAlpha(.45); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(12)
                    }
                }
                Repeater {
                    model: viewer.people
                    Text {
                        required property var modelData
                        Layout.fillWidth: true; Layout.topMargin: 4
                        wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight; textFormat: Text.PlainText
                        text: modelData.label.toLowerCase() + "  " + modelData.people.map(function(person) { return Theme.oneLine(viewer.address(person)) }).join(", ")
                        color: Theme.inkAlpha(.5); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(12)
                    }
                }
                RowLayout {
                    objectName: "attachedEmailNotice"
                    Layout.fillWidth: true; Layout.topMargin: 14; spacing: 9
                    FmIcon { name: "info"; size: 13; color: Theme.inkAlpha(.45) }
                    Text {
                        Layout.fillWidth: true; wrapMode: Text.Wrap; textFormat: Text.PlainText
                        text: "This is an attached file. Its sender and date can’t be checked, so don’t rely on them."
                        color: Theme.inkAlpha(.55); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(12)
                    }
                }
                MessageNotices {
                    Layout.fillWidth: true; Layout.topMargin: visible ? 12 : 0
                    // No name either: the row says "the sender", not who this claims to be.
                    message: ({id: viewer.attachment.id})
                    htmlBody: viewer.htmlShown ? htmlBody.item : null
                }
                Text {
                    objectName: "attachedEmailEncrypted"
                    visible: !!viewer.email && viewer.email.encrypted
                    Layout.fillWidth: true; Layout.topMargin: 20; wrapMode: Text.Wrap; textFormat: Text.PlainText
                    text: "This email is encrypted. fuckMail doesn’t decrypt attached emails. Download it to open it in another app."
                    color: Theme.inkAlpha(.72); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(13)
                }
                Loader {
                    id: htmlBody
                    active: viewer.htmlMode; visible: viewer.htmlShown
                    Layout.fillWidth: true; Layout.topMargin: 16
                    sourceComponent: HtmlMessageBody {
                        message: ({id: viewer.email.id, source_version: viewer.email.source_version, source_available: true})
                        account: viewer.account; conversation: backend.selectedId
                        attached: true; quotes: true; active: true
                        onLinkHovered: function(href, box) { const p = mapToItem(Overlay.overlay, box.x, box.y); viewer.linkHovered(href, Qt.rect(p.x, p.y, box.width, box.height)) }
                        onLinkExited: viewer.linkExited()
                    }
                }
                Text {
                    visible: viewer.htmlMode && !!htmlBody.item && htmlBody.item.failed && !!htmlBody.item.failure
                    Layout.fillWidth: true; Layout.topMargin: 16; wrapMode: Text.Wrap; textFormat: Text.PlainText
                    text: htmlBody.item ? htmlBody.item.failure || "" : ""
                    color: Theme.inkAlpha(.5); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(11.5)
                }
                ColumnLayout {
                    id: textBody
                    visible: !!viewer.email && !viewer.email.encrypted && !viewer.htmlShown
                    Layout.fillWidth: true; Layout.topMargin: 16; spacing: 7
                    Repeater {
                        model: viewer.rows
                        MessageTextRow {
                            id: bodyRow
                            objectName: "attachedEmailBody_" + index
                            rows: viewer.rows; gap: textBody.spacing
                            text: viewer.reader ? viewer.reader.presentLinks(modelData.html) : ""
                            Accessible.name: "Text of the attached email"
                            onLinkActivated: function(link) { if (viewer.reader) viewer.reader.openBodyLink(link) }
                            onLinkPointed: function(href, box) { viewer.linkHovered(href, box) }
                            onLinkLeft: viewer.linkExited()
                            TextMenuHandler {}
                        }
                    }
                    Text {
                        objectName: "attachedEmailEmpty"
                        visible: !viewer.rows.length && !viewer.htmlMode; text: "(No text)"
                        color: Theme.inkAlpha(.45); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(13)
                    }
                    Text {
                        visible: !!viewer.email && !!viewer.email.text_truncated; Layout.topMargin: 6
                        text: "This text is shortened. Download the email for all of it."
                        color: Theme.subtle; font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(11.5)
                    }
                }
                RowLayout {
                    visible: viewer.files.length > 0
                    Layout.fillWidth: true; Layout.topMargin: 24; Layout.bottomMargin: 10; spacing: 10
                    Text { objectName: "attachedEmailFiles"; text: (viewer.files.length === 1 ? "1 attachment" : viewer.files.length + " attachments").toUpperCase(); color: Theme.inkAlpha(.4); font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(10.5); font.letterSpacing: .55 }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.line }
                }
                Flow {
                    id: tiles
                    readonly property int columns: Math.max(1, Math.floor((width + 10) / 210))
                    visible: viewer.files.length > 0; Layout.fillWidth: true; spacing: 10
                    Repeater {
                        id: tileRepeater
                        model: viewer.files
                        AttachmentTile {
                            required property var modelData
                            attachment: modelData; account: viewer.account
                            maximumWidth: (tiles.width - (tiles.columns - 1) * 10) / tiles.columns
                            // A file still on Gmail's server is fetched when opened, not to preview.
                            previewActive: viewer.opened && !viewer.isRemote(modelData.id) && y + tiles.y + content.y < page.contentY + page.height && y + height + tiles.y + content.y > page.contentY
                            onOpenMedia: function(item) { viewer.mediaRequested(viewer.files, item) }
                            onOpenEmail: function(item) { viewer.push(item, viewer.email.subject || viewer.attachment.name) }
                        }
                    }
                }
                Text {
                    visible: !!viewer.email && !!viewer.email.attachments_truncated; Layout.topMargin: 8
                    text: "This email has more attachments than can be listed. Download it for all of them."
                    color: Theme.subtle; font.family: Theme.fontFamily; font.pointSize: Theme.fontPoints(11.5)
                }
            }
        }
        Item { id: toastLayer; anchors.fill: parent; z: 5 }
    }
}
