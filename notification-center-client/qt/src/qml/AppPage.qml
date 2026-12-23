pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami
import NotificationCenter

// Every notification of one app (NotificationBackend.browser's appName), newest first,
// NotificationBackend.pageSize a page: live ones in bold, expired ones with a badge, both with a
// dismiss button; dismissed ones as elsewhere.
Kirigami.ScrollablePage {
    id: page

    // Back to the apps (the header's back button). Not backRequested: Kirigami.Page has that.
    signal appsRequested()
    signal clearHistoryRequested()

    readonly property NotificationSection section: NotificationBackend.browser
    // From 0. A separate property so the list scrolls up only when the page really changes.
    readonly property int pageIndex: NotificationBackend.browserPage
    onPageIndexChanged: list.positionViewAtBeginning()

    title: section.appName.length > 0 ? section.appName : i18nc("@title no app name", "Unknown App")

    // The title and buttons are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
        showBack: true
        onBackRequested: page.appsRequested()
    }

    actions: [
        Kirigami.Action {
            icon.name: "checkmark"
            text: i18nc("@action:button", "Dismiss All")
            tooltip: i18nc("@info:tooltip", "Dismiss all of this app's live and expired notifications")
            enabled: NotificationBackend.connected && page.section.total > 0
            onTriggered: NotificationBackend.markAppRead()
        },
        Kirigami.Action {
            icon.name: "edit-clear-history"
            text: i18nc("@action:button", "Clear History")
            displayHint: Kirigami.DisplayHint.IconOnly
            enabled: NotificationBackend.connected && page.section.total > 0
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
        spacing: 0  // The rows make one box.
        currentIndex: -1

        delegate: NotificationEntry {
            width: ListView.view.width
            sideMargin: page.leftPadding
            groupedByApp: true  // One app: one box.
            showAppColumn: false
            showStatus: true
            dismissable: status === "open" || status === "expired"
            onDismissRequested: NotificationBackend.dismiss(notificationId)
            onOpenRequested: NotificationBackend.open(notificationId)
            onLinkActivated: link => NotificationBackend.openLink(link)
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
