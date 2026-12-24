pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami
import NotificationCenter

// The apps that have notifications, as a grid of icons with their names, each with a badge of
// its unread (live plus expired) notifications. Clicking one opens its page.
Kirigami.ScrollablePage {
    id: page

    // The user clicked an app.
    signal appRequested(string appName)

    title: i18nc("@title", "Apps")

    // The title and buttons are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
    }

    actions: [
        Kirigami.Action {
            icon.name: "view-refresh"
            text: i18nc("@action:button", "Refresh")
            displayHint: Kirigami.DisplayHint.IconOnly
            shortcut: StandardKey.Refresh  // F5
            onTriggered: NotificationBackend.refresh()
        }
    ]

    GridView {
        id: grid

        readonly property real minimumCellWidth: Kirigami.Units.gridUnit * 8

        model: NotificationBackend.apps
        // As many columns as fit, sharing the width evenly.
        cellWidth: width / Math.max(1, Math.floor(width / minimumCellWidth))
        cellHeight: Kirigami.Units.gridUnit * 7
        currentIndex: -1

        delegate: Item {
            id: cell

            required property string appName
            required property string iconSource
            required property int unreadCount
            required property int totalCount

            readonly property string displayName: appName.length > 0 ? appName
                                                                      : i18nc("@label no app name", "Unknown App")

            width: GridView.view.cellWidth
            height: GridView.view.cellHeight

            Controls.ItemDelegate {
                id: button

                anchors.fill: parent
                anchors.margins: Kirigami.Units.smallSpacing
                Accessible.name: i18ncp("@info %2 is an app name", "%2, %1 unread", "%2, %1 unread",
                                        cell.unreadCount, cell.displayName)
                Accessible.onPressAction: button.click()  // Screen readers.
                onClicked: page.appRequested(cell.appName)

                Controls.ToolTip.text: i18ncp("@info:tooltip", "%1 unread", "%1 unread", cell.unreadCount)
                                       + " · " + i18ncp("@info:tooltip", "%1 in all", "%1 in all", cell.totalCount)
                Controls.ToolTip.visible: hovered
                Controls.ToolTip.delay: Kirigami.Units.toolTipDelay

                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing

                    Kirigami.Icon {
                        id: appIcon
                        Layout.alignment: Qt.AlignHCenter
                        Layout.topMargin: Kirigami.Units.smallSpacing
                        implicitWidth: Kirigami.Units.iconSizes.large
                        implicitHeight: Kirigami.Units.iconSizes.large
                        source: cell.iconSource
                        fallback: "preferences-desktop-notification-bell"

                        // Unread notifications, over the icon's top-right corner.
                        Rectangle {
                            visible: cell.unreadCount > 0
                            anchors.horizontalCenter: parent.right
                            anchors.verticalCenter: parent.top
                            anchors.horizontalCenterOffset: -Kirigami.Units.smallSpacing
                            anchors.verticalCenterOffset: Kirigami.Units.smallSpacing
                            height: badgeText.implicitHeight + Kirigami.Units.smallSpacing
                            width: Math.max(height, badgeText.implicitWidth + Kirigami.Units.largeSpacing)
                            radius: height / 2
                            color: Kirigami.Theme.highlightColor

                            Controls.Label {
                                id: badgeText
                                anchors.centerIn: parent
                                text: cell.unreadCount > 99 ? "99+" : cell.unreadCount
                                font: Kirigami.Theme.smallFont
                                color: Kirigami.Theme.highlightedTextColor
                            }
                        }
                    }
                    Controls.Label {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignTop
                        text: cell.displayName
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                    }
                }
            }
        }

        Kirigami.PlaceholderMessage {
            anchors.centerIn: parent
            width: parent.width - Kirigami.Units.gridUnit * 4
            visible: grid.count === 0
            icon.name: NotificationBackend.connected ? "view-grid" : "network-disconnect"
            text: NotificationBackend.connected ? i18nc("@info", "No apps have notifications")
                                                : i18nc("@info", "Can't reach notification-centerd")
            explanation: NotificationBackend.connected ? "" : NotificationBackend.errorMessage
        }
    }
}
