pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami
import NotificationCenter

// "All Notifications": the newest few of every list, with buttons to see the rest.
//   Unread: Live, then Expired by day (Today, Yesterday, Older)
//   Dismissed: by day
// Each list shows up to NotificationBackend.overviewRows notifications, grouped by app.
Kirigami.ScrollablePage {
    id: page

    signal moreRequested(string category, string day)
    signal clearHistoryRequested()
    signal appRequested(string appName)

    // The overview's lists, in the order NotificationBackend.overview has them.
    readonly property list<NotificationSection> sections: NotificationBackend.overview

    title: i18nc("@title", "All Notifications")
    // The title and buttons are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
    }

    actions: [
        Kirigami.Action {
            icon.name: "edit-clear-history"
            text: i18nc("@action:button", "Clear History")
            displayHint: Kirigami.DisplayHint.IconOnly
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

    ColumnLayout {
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            visible: NotificationBackend.unreadCount > 0

            Kirigami.Heading {
                Layout.fillWidth: true
                level: 1
                text: i18nc("@title:group %1 is a number", "Unread Notifications (%1)", NotificationBackend.unreadCount)
            }
            Controls.ToolButton {
                icon.name: "checkmark"
                text: i18nc("@action:button", "Mark All as Read")
                onClicked: NotificationBackend.markAllRead("", "")
            }
        }

        Kirigami.Heading {
            Layout.fillWidth: true
            Layout.topMargin: Kirigami.Units.smallSpacing
            visible: NotificationBackend.liveCount > 0
            level: 2
            text: i18nc("@title:group %1 is a number", "Live (%1)", NotificationBackend.liveCount)
        }
        OverviewSection {
            Layout.fillWidth: true
            section: page.sections[0]
            showDayTitle: false
            onMoreRequested: page.moreRequested("live", "")
            onAppRequested: appName => page.appRequested(appName)
        }

        Kirigami.Heading {
            Layout.fillWidth: true
            Layout.topMargin: Kirigami.Units.largeSpacing
            visible: NotificationBackend.expiredCount > 0
            level: 2
            text: i18nc("@title:group %1 is a number", "Expired (%1)", NotificationBackend.expiredCount)
        }
        Repeater {
            model: [1, 2, 3]
            delegate: OverviewSection {
                required property int modelData
                Layout.fillWidth: true
                section: page.sections[modelData]
                onMoreRequested: page.moreRequested("expired", section.day)
                onAppRequested: appName => page.appRequested(appName)
            }
        }

        Kirigami.Heading {
            Layout.fillWidth: true
            Layout.topMargin: NotificationBackend.unreadCount > 0 ? Kirigami.Units.gridUnit : 0
            visible: NotificationBackend.dismissedCount > 0
            level: 1
            text: i18nc("@title:group %1 is a number", "Dismissed Notifications (%1)", NotificationBackend.dismissedCount)
        }
        Repeater {
            model: [4, 5, 6]
            delegate: OverviewSection {
                required property int modelData
                Layout.fillWidth: true
                section: page.sections[modelData]
                onMoreRequested: page.moreRequested("dismissed", section.day)
                onAppRequested: appName => page.appRequested(appName)
            }
        }

        Kirigami.PlaceholderMessage {
            Layout.fillWidth: true
            Layout.topMargin: Kirigami.Units.gridUnit * 4
            visible: !NotificationBackend.connected
                     || NotificationBackend.unreadCount + NotificationBackend.dismissedCount === 0

            icon.name: NotificationBackend.connected ? "notifications" : "network-disconnect"
            text: NotificationBackend.connected ? i18nc("@info", "No notifications yet")
                                                : i18nc("@info", "Can't reach notification-centerd")
            explanation: NotificationBackend.connected ? i18nc("@info", "Notifications will appear here as they arrive.")
                                                       : NotificationBackend.errorMessage

            helpfulAction: NotificationBackend.connected ? null : retryAction

            Kirigami.Action {
                id: retryAction
                icon.name: "view-refresh"
                text: i18nc("@action:button", "Try Again")
                onTriggered: NotificationBackend.refresh()
            }
        }
    }
}
