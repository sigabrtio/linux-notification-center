import QtQuick
import org.kde.kirigami as Kirigami
import org.kde.kirigamiaddons.formcard as FormCard
import NotificationCenter

FormCard.FormCardPage {
    id: page

    // The user wants to leave Settings (its back button).
    signal closeRequested()

    title: i18nc("@title", "Settings")
    // The title and back button are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
        showBack: true
        onBackRequested: page.closeRequested()
    }

    FormCard.FormHeader {
        title: i18nc("@title:group", "Connection")
    }

    FormCard.FormCard {
        FormCard.FormTextDelegate {
            text: i18nc("@label", "Status")
            description: NotificationBackend.connected
                ? i18nc("@info", "Connected to notification-centerd %1 at %2",
                        NotificationBackend.serverVersion, NotificationBackend.socketPath)
                : NotificationBackend.errorMessage
        }

        FormCard.FormDelegateSeparator {}

        FormCard.FormTextFieldDelegate {
            label: i18nc("@label:textbox", "Socket path")
            text: NotificationCenterConfig.socketPath
            placeholderText: i18nc("@info:placeholder", "Default ($XDG_RUNTIME_DIR/notification-center.sock)")
            onEditingFinished: {
                NotificationCenterConfig.socketPath = text.trim();
                NotificationCenterConfig.save();  // Also tells NotificationBackend to reconnect.
            }
        }

        FormCard.FormDelegateSeparator {}

        FormCard.FormSpinBoxDelegate {
            label: i18nc("@label:spinbox", "Refresh every (seconds)")
            from: 1
            to: 60
            value: NotificationCenterConfig.refreshInterval
            // Not onValueModified: Kirigami Addons before 1.12 (Ubuntu 26.04's 1.11) lacks it.
            // valueChanged also fires when the value comes from the setting: skip that case.
            onValueChanged: {
                if (value !== NotificationCenterConfig.refreshInterval) {
                    NotificationCenterConfig.refreshInterval = value;
                    NotificationCenterConfig.save();
                }
            }
        }
    }

    FormCard.FormHeader {
        visible: NotificationBackend.canStartAtLogin
        title: i18nc("@title:group", "At login")
    }

    FormCard.FormCard {
        visible: NotificationBackend.canStartAtLogin

        FormCard.FormSwitchDelegate {
            visible: NotificationBackend.canShowTrayAtLogin
            text: i18nc("@option:check", "Show the tray icon")
            description: i18nc("@info", "Starts this app in the system tray, without opening its window.")
            checked: NotificationCenterConfig.trayAtLogin
            onToggled: {
                NotificationCenterConfig.trayAtLogin = checked;
                NotificationCenterConfig.save();
            }
        }

        FormCard.FormDelegateSeparator {
            visible: NotificationBackend.canShowTrayAtLogin
        }

        FormCard.FormSwitchDelegate {
            text: i18nc("@option:check", "Record notifications")
            // The app starts the service whenever it runs, so with the tray icon it always does.
            readonly property bool implied: NotificationBackend.canShowTrayAtLogin && NotificationCenterConfig.trayAtLogin
            enabled: !implied
            description: implied
                ? i18nc("@info", "Always on with the tray icon, which starts the background service.")
                : i18nc("@info", "Starts the background service. Turned off, it starts when you open this app.")
            checked: implied || NotificationCenterConfig.startAtLogin
            onToggled: {
                NotificationCenterConfig.startAtLogin = checked;
                NotificationCenterConfig.save();
            }
        }
    }

    FormCard.FormHeader {
        title: i18nc("@title:group", "Window")
    }

    FormCard.FormCard {
        FormCard.FormSwitchDelegate {
            text: i18nc("@option:check", "Keep running in the system tray when closed")
            description: i18nc("@info", "Quit from the app menu, the tray icon's menu, or with Ctrl+Q.")
            checked: NotificationCenterConfig.closeToTray
            onToggled: {
                NotificationCenterConfig.closeToTray = checked;
                NotificationCenterConfig.save();
            }
        }
    }
}
