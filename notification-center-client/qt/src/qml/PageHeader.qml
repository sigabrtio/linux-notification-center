pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import org.kde.kirigami as Kirigami

// A page's title and its actions, drawn as part of the page (its own background, no bar), for
// pages that hide Kirigami's toolbar (globalToolBarStyle: None), and, rightmost, the app menu
// (About, Quit). Actions marked Kirigami.DisplayHint.IconOnly show only their icon, with their
// text as a tooltip; their shortcuts work through the buttons.
Item {
    id: header

    required property Kirigami.Page page
    // Shows a back button before the title (for pages pushed over others, such as Settings).
    property bool showBack: false

    signal backRequested()

    implicitHeight: row.implicitHeight + Kirigami.Units.largeSpacing * 2

    RowLayout {
        id: row

        anchors {
            left: parent.left
            right: parent.right
            verticalCenter: parent.verticalCenter
            // Line up with the page's content.
            leftMargin: header.page.leftPadding
            rightMargin: header.page.rightPadding
        }
        spacing: Kirigami.Units.smallSpacing

        Controls.ToolButton {
            visible: header.showBack
            icon.name: "go-previous"
            text: i18nc("@action:button", "Back")
            display: Controls.AbstractButton.IconOnly
            Controls.ToolTip.text: text
            Controls.ToolTip.visible: hovered
            Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
            onClicked: header.backRequested()
        }

        Kirigami.Heading {
            Layout.fillWidth: true
            level: 1
            text: header.page.title
            elide: Text.ElideRight
        }

        Repeater {
            model: header.page.actions
            delegate: Controls.ToolButton {
                required property Kirigami.Action modelData
                readonly property bool iconOnly: (modelData.displayHint & Kirigami.DisplayHint.IconOnly) !== 0

                action: modelData
                visible: modelData.visible
                display: iconOnly ? Controls.AbstractButton.IconOnly : Controls.AbstractButton.TextBesideIcon
                Controls.ToolTip.text: modelData.text
                Controls.ToolTip.visible: iconOnly && hovered
                Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
            }
        }

        // The app menu, always last.
        Controls.ToolButton {
            id: menuButton
            icon.name: "application-menu"
            text: i18nc("@action:button", "Menu")
            display: Controls.AbstractButton.IconOnly
            down: appMenu.visible
            Controls.ToolTip.text: text
            Controls.ToolTip.visible: hovered && !appMenu.visible
            Controls.ToolTip.delay: Kirigami.Units.toolTipDelay
            onClicked: appMenu.popup(menuButton, 0, menuButton.height)

            Controls.Menu {
                id: appMenu

                Controls.MenuItem {
                    icon.name: "help-about"
                    text: i18nc("@action:inmenu", "About Notification Center")
                    onTriggered: (Controls.ApplicationWindow.window as Main)?.showAbout()
                }
                Controls.MenuSeparator {}
                Controls.MenuItem {
                    icon.name: "application-exit"
                    // Quits, even when closing the window would only hide it to the tray.
                    text: i18nc("@action:inmenu", "Quit")
                    onTriggered: Qt.quit()
                }
            }
        }
    }
}
