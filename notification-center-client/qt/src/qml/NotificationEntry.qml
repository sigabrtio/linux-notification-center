import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami

// One row of a notification list: its part of its group's box.
//
// A group is one app's notifications in lists grouped by app, or a single notification
// otherwise. Each group is one box: the app's icon and name on the left, the notifications on
// the right with a line between them. Rows are separate list items, so each draws its slice of
// the box: the first the rounded top, the last the rounded bottom. The model says which row
// starts and ends a group (startsApp, endsApp). The icon is the first row's, which is the
// group's newest notification (apps such as System Notifications send a different icon each
// time).
ColumnLayout {
    id: entry

    // Filled from the model's roles (see NotificationModel::roleNames).
    required property real notificationId
    required property string appName
    required property string summary
    required property string bodyMarkup
    required property date createdAt
    required property string iconSource
    required property bool startsApp
    required property bool endsApp
    required property int appCount
    required property string opens
    required property string status  // "open", "expired", "dismissed", "closed_by_app", ...

    // False for notifications that are already dismissed: no dismiss button.
    property bool dismissable: true
    // True in lists grouped by app; otherwise every notification is a group of its own.
    property bool groupedByApp: false
    // False in a list of one app's notifications: the page names the app, so no app column.
    property bool showAppColumn: true
    // In a list of every status (one app's page): live ones in bold, like unread mail, and
    // expired ones with a badge. Elsewhere a list holds one category: every title is bold.
    property bool showStatus: false

    readonly property bool startsGroup: groupedByApp ? startsApp : true
    readonly property bool endsGroup: groupedByApp ? endsApp : true
    readonly property int groupSize: groupedByApp ? appCount : 1

    signal dismissRequested()
    signal openRequested()
    signal linkActivated(string link)
    // The user clicked the app's icon or name: show all of its notifications.
    signal appRequested()

    // Space left and right of the box, for lists that fill the page's width (a ListView positions
    // its rows itself, so the margin is inside the row).
    property real sideMargin: 0

    spacing: 0
    // The group's first row draws the app column over the rows below it, which are separate
    // list items drawn later: raise it above them.
    z: startsGroup ? 1 : 0

    // This row's slice of its group's box.
    Item {
        Layout.fillWidth: true
        Layout.leftMargin: entry.sideMargin
        Layout.rightMargin: entry.sideMargin
        // Space between one box and the next.
        Layout.topMargin: entry.startsGroup ? Kirigami.Units.largeSpacing : 0
        // At least this row's share of the app column's height, so the group's box always fits
        // the column, which the first row draws over all of them.
        implicitHeight: Math.max(notification.implicitHeight + notification.anchors.topMargin
                                     + notification.anchors.bottomMargin,
                                 (entry.showAppColumn ? appColumn.implicitHeight : 0) / Math.max(1, entry.groupSize))

        // The box's frame: one rounded rectangle, stretched past this slice's top unless the
        // group starts here and past its bottom unless it ends here, then clipped. So only the
        // first slice shows the top corners and the last the bottom ones.
        Item {
            anchors.fill: parent
            clip: true

            Rectangle {
                readonly property real overhang: radius + border.width

                Kirigami.Theme.colorSet: Kirigami.Theme.View
                Kirigami.Theme.inherit: false

                x: 0
                y: entry.startsGroup ? 0 : -overhang
                width: parent.width
                height: parent.height + (entry.startsGroup ? 0 : overhang) + (entry.endsGroup ? 0 : overhang)
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.backgroundColor
                border.width: 1
                border.color: Kirigami.ColorUtils.linearInterpolation(Kirigami.Theme.backgroundColor,
                                                                      Kirigami.Theme.textColor,
                                                                      Kirigami.Theme.frameContrast)
            }
        }

        // The app column: the app's icon and name. Every row lays it out the same way (to know
        // its height), but only the group's first row shows it, reaching down over the rows
        // below (see the entry's z).
        ColumnLayout {
            id: appColumn

            anchors.top: parent.top
            anchors.left: parent.left
            // Hidden, it keeps a margin's width: the notification starts at its right edge.
            width: entry.showAppColumn ? Kirigami.Units.gridUnit * 6 : Kirigami.Units.largeSpacing
            visible: entry.showAppColumn
            opacity: entry.startsGroup ? 1 : 0
            spacing: Kirigami.Units.smallSpacing

            // Clicking the icon or name opens the app's page. Only on the row that shows the
            // column (the others' copies are invisible and must not take clicks).
            HoverHandler {
                id: appHover
                enabled: entry.showAppColumn && entry.startsGroup
                cursorShape: Qt.PointingHandCursor
            }
            TapHandler {
                enabled: entry.showAppColumn && entry.startsGroup
                onTapped: entry.appRequested()
            }
            Controls.ToolTip.text: i18nc("@info:tooltip %1 is an app name", "Show all notifications from %1",
                                         appName.text)
            Controls.ToolTip.visible: appHover.hovered
            Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
            Accessible.role: Accessible.Button
            Accessible.name: Controls.ToolTip.text
            Accessible.onPressAction: entry.appRequested()  // Screen readers.

            Kirigami.Icon {
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: Kirigami.Units.largeSpacing
                implicitWidth: Kirigami.Units.iconSizes.large
                implicitHeight: Kirigami.Units.iconSizes.large
                // Resolved in C++ (icon_source): the notification's icon, else its .desktop
                // file's, else a guess from the app name; the bell when the theme has none.
                source: entry.iconSource
                fallback: "preferences-desktop-notification-bell"
            }
            Controls.Label {
                id: appName
                Layout.fillWidth: true
                Layout.leftMargin: Kirigami.Units.smallSpacing
                Layout.rightMargin: Kirigami.Units.smallSpacing
                Layout.bottomMargin: Kirigami.Units.largeSpacing
                horizontalAlignment: Text.AlignHCenter
                text: entry.appName.length > 0 ? entry.appName : i18nc("@label no app name", "Unknown App")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                font.underline: appHover.hovered
            }
        }

        // The notification, top-aligned, with a line along the slice's bottom unless it is the
        // group's last.
        NotificationDelegate {
            id: notification

            anchors.top: parent.top
            anchors.left: appColumn.right
            anchors.right: parent.right
            anchors.topMargin: Kirigami.Units.largeSpacing
            anchors.bottomMargin: Kirigami.Units.largeSpacing
            anchors.rightMargin: Kirigami.Units.largeSpacing
            summary: entry.summary
            bodyMarkup: entry.bodyMarkup
            createdAt: entry.createdAt
            dismissable: entry.dismissable
            opens: entry.opens
            emphasized: !entry.showStatus || entry.status === "open"
            expired: entry.showStatus && entry.status === "expired"
            onDismissRequested: entry.dismissRequested()
            onOpenRequested: entry.openRequested()
            onLinkActivated: link => entry.linkActivated(link)
        }
        Kirigami.Separator {
            anchors.bottom: parent.bottom
            anchors.left: appColumn.right
            anchors.right: parent.right
            anchors.rightMargin: Kirigami.Units.largeSpacing
            visible: !entry.endsGroup
        }
    }
}
