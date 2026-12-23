pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami
import NotificationCenter

// One category (Live, Expired or Dismissed), optionally one day of it, NotificationBackend.pageSize
// notifications a page, grouped by app. Which one is NotificationBackend.browser's filter.
Kirigami.ScrollablePage {
    id: page

    signal clearHistoryRequested()
    // The user clicked an app's icon: show all of its notifications.
    signal appRequested(string appName)

    readonly property NotificationSection section: NotificationBackend.browser
    readonly property bool dismissedCategory: section.category === "dismissed"
    // From 0. A separate property so the list scrolls up only when the page really changes.
    readonly property int pageIndex: NotificationBackend.browserPage
    onPageIndexChanged: list.positionViewAtBeginning()

    function categoryTitle(key: string): string {
        switch (key) {
        case "live":
            return i18nc("@title", "Live Notifications");
        case "expired":
            return i18nc("@title", "Expired Notifications");
        default:
            return i18nc("@title", "Dismissed Notifications");
        }
    }

    function dayTitle(key: string): string {
        switch (key) {
        case "today":
            return i18nc("@title notifications from", "Today");
        case "yesterday":
            return i18nc("@title notifications from", "Yesterday");
        default:
            return i18nc("@title notifications from", "Older");
        }
    }

    title: section.day.length > 0
           ? i18nc("@title %1 is a category, %2 a day", "%1 · %2", categoryTitle(section.category), dayTitle(section.day))
           : categoryTitle(section.category)

    // The title and buttons are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
    }

    actions: [
        Kirigami.Action {
            icon.name: "checkmark"
            text: i18nc("@action:button", "Mark All as Read")
            visible: !page.dismissedCategory
            enabled: NotificationBackend.connected && page.section.total > 0
            onTriggered: NotificationBackend.markAllRead(page.section.category, page.section.day)
        },
        Kirigami.Action {
            icon.name: "edit-clear-history"
            text: i18nc("@action:button", "Clear History")
            displayHint: Kirigami.DisplayHint.IconOnly
            visible: page.dismissedCategory
            enabled: NotificationBackend.connected && NotificationBackend.dismissedCount > 0
            onTriggered: page.clearHistoryRequested()
        },
        Kirigami.Action {
            icon.name: "view-refresh"
            text: i18nc("@action:button", "Refresh")
            displayHint: Kirigami.DisplayHint.IconOnly
            shortcut: StandardKey.Refresh  // F5
            onTriggered: NotificationBackend.refresh()
        }
    ]

    ListView {
        id: list

        model: page.section.notifications
        spacing: 0  // Rows of one box must touch; boxes carry their own gaps.
        currentIndex: -1

        delegate: NotificationEntry {
            width: ListView.view.width
            // The page's side padding, as on the overview, so the boxes line up with the header.
            sideMargin: page.leftPadding
            groupedByApp: true
            dismissable: !page.dismissedCategory
            onDismissRequested: NotificationBackend.dismiss(notificationId)
            onOpenRequested: NotificationBackend.open(notificationId)
            onLinkActivated: link => NotificationBackend.openLink(link)
            onAppRequested: page.appRequested(appName)
        }

        Kirigami.PlaceholderMessage {
            anchors.centerIn: parent
            width: parent.width - Kirigami.Units.gridUnit * 4
            visible: list.count === 0
            icon.name: NotificationBackend.connected ? "notifications" : "network-disconnect"
            text: NotificationBackend.connected ? i18nc("@info", "Nothing here")
                                                : i18nc("@info", "Can't reach notification-centerd")
            explanation: NotificationBackend.connected ? "" : NotificationBackend.errorMessage
        }
    }

    // Paging, when there is more than one page.
    footer: Controls.ToolBar {
        visible: NotificationBackend.browserPageCount > 1

        contentItem: RowLayout {
            spacing: Kirigami.Units.largeSpacing

            Controls.Label {
                Layout.fillWidth: true
                // e.g. "51–100 of 340"
                text: i18nc("@info:status %1-%2 is a range, %3 the total", "%1–%2 of %3",
                            page.pageIndex * NotificationBackend.pageSize + 1,
                            Math.min((page.pageIndex + 1) * NotificationBackend.pageSize, page.section.total),
                            page.section.total)
                color: Kirigami.Theme.disabledTextColor
            }
            Controls.ToolButton {
                icon.name: "go-previous"
                text: i18nc("@action:button", "Previous")
                enabled: page.pageIndex > 0
                onClicked: NotificationBackend.showPage(page.pageIndex - 1)
            }
            Controls.Label {
                text: i18nc("@info:status %1 and %2 are numbers", "Page %1 of %2", page.pageIndex + 1,
                            NotificationBackend.browserPageCount)
            }
            Controls.ToolButton {
                icon.name: "go-next"
                text: i18nc("@action:button", "Next")
                enabled: page.pageIndex + 1 < NotificationBackend.browserPageCount
                onClicked: NotificationBackend.showPage(page.pageIndex + 1)
            }
        }
    }
}
