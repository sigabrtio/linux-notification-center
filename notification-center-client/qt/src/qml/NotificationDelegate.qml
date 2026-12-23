import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami

// One notification inside its group's box (see NotificationEntry): summary, body, the time it
// arrived, and (for unread ones) a dismiss button. The box shows the app's icon and name.
// Clicking the text opens what the notification is about (see click_target.hpp).
RowLayout {
    id: notification

    required property string summary
    // The body as safe StyledText (NotificationModel's bodyMarkup: body_markup()).
    required property string bodyMarkup
    required property date createdAt
    // What clicking it opens, for the tooltip: a file, a web site or the app.
    required property string opens

    // False for notifications that are already dismissed: no dismiss button.
    property bool dismissable: true
    // The title in bold (an unread notification in a list that shows every status).
    property bool emphasized: true
    // Shows an "Expired" badge.
    property bool expired: false

    signal dismissRequested()
    signal openRequested()
    // A link in the body was clicked.
    signal linkActivated(string link)

    // Today: just the time; earlier: date and time. Both in the user's locale.
    readonly property string timeText: {
        const today = new Date();
        const format = createdAt.toDateString() === today.toDateString()
            ? Qt.locale().timeFormat(Locale.ShortFormat)
            : Qt.locale().dateTimeFormat(Locale.ShortFormat);
        return Qt.formatDateTime(createdAt, format);
    }

    spacing: Kirigami.Units.largeSpacing

    ColumnLayout {
        Layout.fillWidth: true
        spacing: 0

        HoverHandler {
            id: textHover
            cursorShape: Qt.PointingHandCursor
        }
        TapHandler {
            // A click on a link in the body opens only the link.
            onTapped: {
                if (bodyLabel.hoveredLink.length === 0) {
                    notification.openRequested();
                }
            }
        }
        // Over a link: where it goes; elsewhere: what clicking the notification opens.
        Controls.ToolTip.text: bodyLabel.hoveredLink.length > 0
            ? bodyLabel.hoveredLink
            : i18nc("@info:tooltip %1 is a file, web site or app", "Open %1", notification.opens)
        Controls.ToolTip.visible: textHover.hovered && (bodyLabel.hoveredLink.length > 0 || notification.opens.length > 0)
        Controls.ToolTip.delay: Kirigami.Units.toolTipDelay

        Controls.Label {
            Layout.fillWidth: true
            text: notification.summary
            textFormat: Text.PlainText
            font.bold: notification.emphasized
            font.underline: textHover.hovered
            elide: Text.ElideRight
        }
        Controls.Label {
            id: bodyLabel
            Layout.fillWidth: true
            visible: text.length > 0
            // Bold, italic, underline, line breaks and web links; images and anything else were
            // removed by body_markup().
            text: notification.bodyMarkup
            textFormat: Text.StyledText
            onLinkActivated: link => notification.linkActivated(link)
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
        }
    }

    // Timed out without being dismissed.
    Controls.Label {
        visible: notification.expired
        text: i18nc("@info:status a notification", "Expired")
        font: Kirigami.Theme.smallFont
        color: Kirigami.Theme.neutralTextColor
        leftPadding: Kirigami.Units.smallSpacing
        rightPadding: Kirigami.Units.smallSpacing
        topPadding: Kirigami.Units.smallSpacing / 2
        bottomPadding: Kirigami.Units.smallSpacing / 2
        background: Rectangle {
            radius: height / 2
            color: "transparent"
            border.width: 1
            border.color: Kirigami.Theme.neutralTextColor
        }
    }

    // When it arrived; the full date and time on hover.
    Controls.Label {
        text: notification.timeText
        color: Kirigami.Theme.disabledTextColor

        HoverHandler {
            id: timeHover
        }
        Controls.ToolTip.text: Qt.formatDateTime(notification.createdAt, Qt.locale().dateTimeFormat(Locale.LongFormat))
        Controls.ToolTip.visible: timeHover.hovered
        Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
    }

    Controls.ToolButton {
        visible: notification.dismissable
        icon.name: "dialog-close"
        text: i18nc("@action:button", "Dismiss")
        display: Controls.AbstractButton.IconOnly
        Controls.ToolTip.text: text
        Controls.ToolTip.visible: hovered
        Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
        onClicked: notification.dismissRequested()
    }
}
