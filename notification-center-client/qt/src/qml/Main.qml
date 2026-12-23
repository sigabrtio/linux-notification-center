pragma ComponentBehavior: Bound

import QtQuick
import org.kde.kirigami as Kirigami
import NotificationCenter

// The window: a sidebar with the views, and the current view's page.
//   All: the overview (the newest of each category and day)
//   Live / Expired / Dismissed: one category, a page at a time
//   Apps: a grid of the apps with notifications; clicking one shows its notifications
Kirigami.ApplicationWindow {
    id: root

    // The sidebar's selection: "all", "live", "expired", "dismissed" or "apps" (also while one
    // app's page is open).
    property string currentView: "all"
    // The page open over the views ("settings", "about"; empty: none). The sidebar marks it
    // instead of the view (nothing, for About).
    readonly property string layerView: pageStack.layers.depth > 1 ? (pageStack.layers.currentItem?.objectName ?? "") : ""
    onCurrentViewChanged: markSidebar()
    onLayerViewChanged: markSidebar()  // Also when a layer closes with its back button.

    // Marks the sidebar entry for what is shown. Set here, not bound: an action toggles its own
    // `checked` when clicked, which would replace a binding (clicking the marked entry again
    // would unmark it).
    function markSidebar() {
        for (const action of drawer.actions) {
            if (action.checkable) {
                action.checked = action.view === (layerView !== "" ? layerView : currentView);
            }
        }
    }

    // Opens a page over the views (unless it is already the one on top).
    function showLayer(view: string, component: Component) {
        if (layerView !== view) {
            pageStack.layers.push(component);
        }
        markSidebar();  // Even when nothing changed: the click toggled the entry.
    }

    // The About page (from the app menu).
    function showAbout() {
        showLayer("about", aboutPage);
    }

    // Settings and About are layers over the pages: close them, or they would hide the view.
    function closeLayers() {
        while (pageStack.layers.depth > 1) {
            pageStack.layers.pop();
        }
    }

    // Shows every notification of one app (from the Apps grid, or an app's icon in any list).
    // The sidebar marks Apps.
    function showApp(appName: string) {
        closeLayers();
        currentView = "apps";
        markSidebar();
        NotificationBackend.openApp(appName);
        pageStack.replace(appPage);
    }

    // Shows a view; for a category, optionally only one day of it ("today", "yesterday",
    // "older"), as the overview's "Show all" buttons ask.
    function showView(view: string, day: string) {
        closeLayers();
        currentView = view;
        markSidebar();  // Even when the view is the same: the click toggled the entry.
        if (view === "all") {
            NotificationBackend.showOverview();
            pageStack.replace(overviewPage);
        } else if (view === "apps") {
            NotificationBackend.showApps();
            pageStack.replace(appsPage);
        } else {
            NotificationBackend.openCategory(view, day);
            pageStack.replace(categoryPage);
        }
    }

    title: i18nc("@title:window", "Notification Center")
    width: Kirigami.Units.gridUnit * 55
    height: Kirigami.Units.gridUnit * 35
    minimumWidth: Kirigami.Units.gridUnit * 25
    minimumHeight: Kirigami.Units.gridUnit * 20

    globalDrawer: Kirigami.GlobalDrawer {
        id: drawer
        // A sidebar that stays open on wide windows; on narrow ones it slides in from a menu
        // button.
        modal: !root.wideScreen
        width: Kirigami.Units.gridUnit * 13

        actions: [
            Kirigami.Action {
                icon.name: "view-list-details"
                text: i18nc("@action:inmenu", "All Notifications")
                checkable: true
                readonly property string view: "all"
                onTriggered: root.showView(view, "")
            },
            Kirigami.Action {
                icon.name: "notification-active"
                text: i18nc("@action:inmenu %1 is a number", "Live (%1)", NotificationBackend.liveCount)
                checkable: true
                readonly property string view: "live"
                onTriggered: root.showView(view, "")
            },
            Kirigami.Action {
                icon.name: "chronometer"
                text: i18nc("@action:inmenu %1 is a number", "Expired (%1)", NotificationBackend.expiredCount)
                checkable: true
                readonly property string view: "expired"
                onTriggered: root.showView(view, "")
            },
            Kirigami.Action {
                icon.name: "notification-inactive"
                text: i18nc("@action:inmenu %1 is a number", "Dismissed (%1)", NotificationBackend.dismissedCount)
                checkable: true
                readonly property string view: "dismissed"
                onTriggered: root.showView(view, "")
            },
            Kirigami.Action {
                icon.name: "view-grid"
                text: i18nc("@action:inmenu", "Apps")
                checkable: true
                readonly property string view: "apps"
                onTriggered: root.showView(view, "")
            },
            Kirigami.Action {
                separator: true
            },
            Kirigami.Action {
                icon.name: "configure"
                text: i18nc("@action:inmenu", "Settings")
                readonly property string view: "settings"
                checkable: true
                onTriggered: root.showLayer("settings", settingsPage)
            }
        ]
    }

    pageStack.initialPage: overviewPage
    Component.onCompleted: markSidebar()
    pageStack.globalToolBar.showNavigationButtons: Kirigami.ApplicationHeaderStyle.NoNavigationButtons

    // Ctrl+Q quits even when closing the window only hides it to the tray.
    Shortcut {
        sequences: [StandardKey.Quit]
        onActivated: Qt.quit()
    }

    // Failed dismissals etc.: a short message at the bottom of the window.
    Connections {
        target: NotificationBackend
        function onActionFailed(message: string) {
            root.showPassiveNotification(message);
        }
    }

    // Deleting history can't be undone: ask first.
    Kirigami.PromptDialog {
        id: clearHistoryDialog
        title: i18nc("@title:dialog", "Clear History?")
        subtitle: i18nc("@info", "All dismissed notifications will be deleted, including ones not shown. Unread notifications are kept. This can't be undone.")
        standardButtons: Kirigami.Dialog.Cancel
        customFooterActions: [
            Kirigami.Action {
                icon.name: "edit-delete"
                text: i18nc("@action:button", "Delete History")
                onTriggered: {
                    NotificationBackend.clearHistory();
                    clearHistoryDialog.close();
                }
            }
        ]
    }

    // The same for one app's history.
    Kirigami.PromptDialog {
        id: clearAppHistoryDialog
        title: i18nc("@title:dialog", "Clear History?")
        subtitle: i18nc("@info %1 is an app name", "All of %1's dismissed notifications will be deleted, including ones not shown. Its unread notifications are kept. This can't be undone.",
                        NotificationBackend.browser.appName.length > 0 ? NotificationBackend.browser.appName
                                                                       : i18nc("@label no app name", "Unknown App"))
        standardButtons: Kirigami.Dialog.Cancel
        customFooterActions: [
            Kirigami.Action {
                icon.name: "edit-delete"
                text: i18nc("@action:button", "Delete History")
                onTriggered: {
                    NotificationBackend.clearAppHistory();
                    clearAppHistoryDialog.close();
                }
            }
        ]
    }

    Component {
        id: overviewPage
        OverviewPage {
            onMoreRequested: (category, day) => root.showView(category, day)
            onClearHistoryRequested: clearHistoryDialog.open()
            onAppRequested: appName => root.showApp(appName)
        }
    }

    Component {
        id: categoryPage
        CategoryPage {
            onClearHistoryRequested: clearHistoryDialog.open()
            onAppRequested: appName => root.showApp(appName)
        }
    }

    Component {
        id: appsPage
        AppsPage {
            onAppRequested: appName => root.showApp(appName)
        }
    }

    Component {
        id: appPage
        AppPage {
            onAppsRequested: root.showView("apps", "")
            onClearHistoryRequested: clearAppHistoryDialog.open()
        }
    }

    Component {
        id: settingsPage
        SettingsPage {
            objectName: "settings"  // layerView
            onCloseRequested: root.pageStack.layers.pop()
        }
    }

    Component {
        id: aboutPage
        AboutAppPage {
            objectName: "about"  // layerView
            onCloseRequested: root.pageStack.layers.pop()
        }
    }
}
