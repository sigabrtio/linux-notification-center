#pragma once

#include <KStatusNotifierItem>
#include <QObject>
#include <QWindow>

#include "backend/notification_backend.hpp"

namespace ncc::app {

    // The app's system tray icon (a StatusNotifierItem, as Plasma's tray expects).
    //
    // Left click shows or hides the window; the menu has Restore/Minimize and Quit. With nothing
    // unread the icon is "passive", which Plasma tucks into the tray's overflow; with unread
    // notifications it becomes active and visible, and its tooltip says how many.
    class TrayIcon : public QObject {
        Q_OBJECT

    private:
        KStatusNotifierItem* item;  // Owned through the QObject parent (this).
        NotificationBackend* backend;

        void update_status();

    public:
        // window: the main window the icon toggles. backend: where the unread count comes from.
        // Neither is owned; both must outlive this object.
        TrayIcon(QWindow* window, NotificationBackend* backend, QObject* parent);

        // Un-copyable
        TrayIcon(const TrayIcon&) = delete;
        TrayIcon(TrayIcon&&) = delete;
        TrayIcon& operator=(const TrayIcon&) = delete;
    };

}
