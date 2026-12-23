pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami
import NotificationCenter

// One list of the overview (e.g. "expired, yesterday"): an optional day title, the newest
// notifications grouped by app, and a button to see all of them when there are more.
// Hidden when the list is empty.
ColumnLayout {
    id: block

    required property NotificationSection section
    // False for the live list, which has no days.
    property bool showDayTitle: true

    // The user wants all of this list: its category, filtered to its day.
    signal moreRequested()
    // The user clicked an app's icon: show all of its notifications.
    signal appRequested(string appName)

    function dayTitle(key: string): string {
        switch (key) {
        case "today":
            return i18nc("@title:group notifications from", "Today");
        case "yesterday":
            return i18nc("@title:group notifications from", "Yesterday");
        default:
            return i18nc("@title:group notifications from", "Older");
        }
    }

    visible: section.total > 0
    spacing: 0  // Rows of one box must touch; boxes carry their own gaps.

    Kirigami.ListSectionHeader {
        Layout.fillWidth: true
        Layout.topMargin: Kirigami.Units.smallSpacing
        visible: block.showDayTitle
        text: i18nc("@title:group %1 is a day, %2 a number", "%1 (%2)", block.dayTitle(block.section.day),
                    block.section.total)
    }

    Repeater {
        model: block.section.notifications
        delegate: NotificationEntry {
            Layout.fillWidth: true
            groupedByApp: true
            dismissable: block.section.category !== "dismissed"
            onDismissRequested: NotificationBackend.dismiss(notificationId)
            onOpenRequested: NotificationBackend.open(notificationId)
            onLinkActivated: link => NotificationBackend.openLink(link)
            onAppRequested: block.appRequested(appName)
        }
    }

    Controls.Button {
        Layout.alignment: Qt.AlignRight
        Layout.topMargin: Kirigami.Units.smallSpacing
        visible: block.section.total > block.section.notifications.count
        flat: true
        icon.name: "go-next"
        text: i18nc("@action:button %1 is a number", "Show all %1…", block.section.total)
        onClicked: block.moreRequested()
    }
}
