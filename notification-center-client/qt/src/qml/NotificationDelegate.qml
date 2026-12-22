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
    required property string body
    required property date createdAt
    // What clicking it opens, for the tooltip: a file, a web site or the app.
    required property string opens

    // False for notifications that are already dismissed: no dismiss button.
    property bool dismissable: true

    signal dismissRequested()
    signal openRequested()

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
            onTapped: notification.openRequested()
        }
        Controls.ToolTip.text: i18nc("@info:tooltip %1 is a file, web site or app", "Open %1", notification.opens)
        Controls.ToolTip.visible: textHover.hovered && notification.opens.length > 0
        Controls.ToolTip.delay: Kirigami.Units.toolTipDelay

        Controls.Label {
            Layout.fillWidth: true
            text: notification.summary
            textFormat: Text.PlainText
            font.bold: true
            font.underline: textHover.hovered
            elide: Text.ElideRight
        }
        Controls.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            // Plain text for now: notification markup can contain links and images.
            text: notification.body
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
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
