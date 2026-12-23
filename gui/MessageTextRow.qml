// One row of a message's plain text: a passage, a forward's label or header
// block, or quoted history, one indent and bar per level. The reader and
// AttachedEmailViewer list the rows of ReceivedBody with it; the owner
// supplies the text with its links prepared, opens links and shows the menu.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

TextArea {
    id: row
    required property var modelData
    required property int index
    // Every row of this message, and the space between them, so a quote's bar
    // can run on into the next.
    property var rows: []
    property real gap: 0
    // The search's phrases, tinted where they appear.
    property var phrases: []
    property color ink: Theme.text
    // A forward's rows: its label, header block, text, and the history it
    // quotes.
    readonly property string kind: modelData.kind || ""
    readonly property int level: modelData.depth || 0
    // A quoted line the original does not have: an answer inside the quote.
    readonly property bool added: !!modelData.added
    // `box` is in overlay coordinates.
    signal linkPointed(string href, rect box)
    signal linkLeft()
    // Search matches tinted in the document.
    readonly property var matchKey: [phrases, Theme.matchTint]
    onMatchKeyChanged: backend.markDocument(row, phrases, Theme.matchTint)
    Component.onCompleted: { backend.drawWholeText(row); backend.markDocument(row, phrases, Theme.matchTint) }
    onTextChanged: backend.drawWholeText(row)
    Layout.fillWidth: true
    readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap; textFormat: TextEdit.RichText
    palette.link: Theme.text
    color: kind === "forward" ? Theme.inkAlpha(.5) : kind === "headers" ? Theme.inkAlpha(.72)
        : added ? Theme.text : kind === "quote" || kind === "attribution" ? Theme.inkAlpha(.55) : ink
    font.family: Theme.fontFamily
    font.pointSize: Theme.fontPoints(kind === "forward" ? 10.5 : kind === "headers" || kind === "attribution" ? 12 : kind === "quote" ? 13 : 14)
    font.capitalization: kind === "forward" ? Font.AllUppercase : Font.MixedCase
    font.letterSpacing: kind === "forward" ? 0.6 : 0
    leftPadding: level * 16; rightPadding: 0
    topPadding: kind === "forward" && index > 0 ? 14 : 0
    bottomPadding: kind === "headers" ? 10 : kind === "quote" ? 12 : kind === "attribution" ? 6 : 0
    background: null
    // The app's own text menu, not Qt's.
    ContextMenu.menu: null
    // An added line sits on an accent tint, its bar in the accent.
    Rectangle {
        visible: row.added; z: -1; radius: 3; color: Theme.accentAlpha(.1)
        x: row.level * 16 - 6; y: -3; width: row.width - x; height: row.height - row.bottomPadding + 6
    }
    // A rule above the label sets the forward apart from the note before it.
    Rectangle { visible: row.kind === "forward" && row.index > 0; width: parent.width; height: 1; color: Theme.inkAlpha(.1) }
    // A level's bar runs on into the next row while the quote does.
    readonly property var following: rows[index + 1] || ({})
    Repeater {
        model: row.kind === "quote" ? row.level : 0
        Rectangle {
            required property int index
            readonly property bool continues: row.following.kind === "quote" && row.following.depth > index
            x: index * 16; width: 2; radius: continues ? 0 : 1; color: row.added && index === row.level - 1 ? Theme.accentAlpha(.7) : Theme.inkAlpha(.16)
            height: continues ? row.height + row.gap : row.height - row.bottomPadding
        }
    }
    HoverHandler { id: rowHover }
    onHoveredLinkChanged: {
        if (!hoveredLink) { linkLeft(); return }
        const r = positionToRectangle(positionAt(rowHover.point.position.x, rowHover.point.position.y))
        const p = mapToItem(Overlay.overlay, r.x, r.y)
        linkPointed(hoveredLink, Qt.rect(p.x, p.y, Math.max(1, r.width), r.height))
    }
}
