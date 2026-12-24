#pragma once

#include <functional>
#include <vector>

#include "listener.hpp"
#include "monitor_config.hpp"
#include "notification.hpp"
#include "sqlite_wrapper.hpp"

namespace nc {
    // Records notifications from the session bus (via the DBusListeners) and serves them over an
    // HTTP/JSON API on a Unix domain socket:
    //
    //   GET    /v1/ping                                         -> 200 {"status":"ok","version":"..."}
    //   GET
    //   /v1/notifications?status=open,expired&created_at_gte=T1&created_at_lt=T2&updated_at_lt=T3&app_name=A&offset=0&limit=50
    //                                                           -> 200 [ {notification with status_history}, ... ]
    //                                                              newest first; no status: all of them; the
    //                                                              date bounds (Unix seconds) and app_name are
    //                                                              optional; header X-Total-Count: matches in
    //                                                              all pages
    //   GET    /v1/notifications/{app_name}?offset=0&limit=50   -> the same, for one app (URL-encoded); takes
    //                                                              the same filters (no status: all of them)
    //   GET    /v1/apps                                         -> 200 [ {"app_name", "app_icon", "desktop_entry",
    //                                                              "first_seen_at", "last_seen_at", "total",
    //                                                              "open", "expired"}, ... ]  alphabetical
    //   POST   /v1/notifications/{id}/dismiss?updated_at=T      -> 204, 404 for an unknown id, 409 if
    //                                                              replaced since T (updated_at optional)
    //   POST
    //   /v1/notifications/dismiss?status=open,expired&created_at_gte=T1&created_at_lt=T2&updated_at_lt=T3&app_name=A
    //                                                           -> 200 {"dismissed":N}  (unread only; no status: both)
    //      Both dismiss routes set unread (OPEN, EXPIRED) notifications DISMISSED, then close the
    //      popups of the OPEN ones on the desktop (NotificationCloser). Others are left as they are.
    //   PATCH  /v1/notifications  [{"notification_id":1,"status":"DISMISSED","updated_at":T},...]
    //                                                           -> 200 {"updated":N}    (at most 1000 entries;
    //                                                              409 {"conflicts":[ids]} and no change if
    //                                                              any was replaced since its updated_at)
    //      Changes stored statuses only; it closes no popups.
    //   DELETE /v1/notifications?status=dismissed,closed_by_app&app_name=A
    //                                                           -> 200 {"deleted":N}    (not open or expired;
    //                                                              app_name optional)
    //
    // Errors are {"error":"..."} with status 400 (bad request), 404 (unknown route) or 500.
    // Try it with: curl --unix-socket "$XDG_RUNTIME_DIR/notification-center.sock" http://localhost/v1/notifications
    //
    // Lifecycle for a systemd service (Type=notify): construct, start(), send READY=1, wait for SIGTERM, stop().
    class NotificationCenterServer {
    private:
        std::vector<std::unique_ptr<DBusListener>> listeners;
        NotificationCloser closer;
        NotificationRepository repository;
        std::string socket_path;
        std::unique_ptr<httplib::Server> http;
        std::thread http_thread;

    public:
        // db must outlive the server and already hold the notifications table. config says which
        // listeners to run.
        NotificationCenterServer(SqliteWrapper& db, const std::string& socket_path, const MonitorConfig& config);
        ~NotificationCenterServer();  // Calls stop().

        // Un-copyable
        NotificationCenterServer(const NotificationCenterServer&) = delete;
        NotificationCenterServer(NotificationCenterServer&&) = delete;
        NotificationCenterServer& operator=(const NotificationCenterServer&) = delete;

        // $XDG_RUNTIME_DIR/notification-center.sock. Throws std::runtime_error if XDG_RUNTIME_DIR is unset.
        static std::string default_socket_path();

        // Called, on a listener's thread, if a listener loses the session bus: notifications are no longer
        // recorded from then on, though the API still works. Set before start(). Must not call stop().
        void on_bus_lost(const std::function<void()>& handler);

        // Starts the D-Bus listeners, binds the socket (replacing a stale socket file left by a crashed
        // run) and serves requests on a background thread. Returns once requests are being accepted.
        // Throws std::runtime_error on failure (including another instance already serving the socket),
        // std::logic_error if already started.
        void start();
        // Stops serving, removes the socket file and stops the listeners. Safe to call when not started.
        void stop();
    };
}