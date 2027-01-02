#pragma once

#include <cstdint>
#include <vector>

#include <QtQml/qqmlregistration.h>
#include <KJob>
#include <QJSEngine>
#include <QList>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QtQml/QQmlListProperty>

#include "apps_model.hpp"
#include "autostart_file.hpp"
#include "daemon_launcher.hpp"
#include "notification_section.hpp"

namespace ncc::app {

    // The UI's connection to notification-centerd, as the QML singleton "NotificationBackend".
    //
    // Four views of the notifications:
    //   - the overview: for live notifications and each day of expired and dismissed ones, the
    //     newest overviewRows, and how many there are in all;
    //   - the browser: one category (optionally one day of it), pageSize at a time;
    //   - the apps: every app with notifications, with its unread count (GET /v1/apps);
    //   - one app: every notification of one app, any status, pageSize at a time, in the
    //     browser (its filter has the app's name).
    //
    // Only one of them is open at a time (showOverview, openCategory, showApps, openApp), and
    // only that one is fetched: every RefreshInterval seconds (the daemon cannot push changes
    // yet), and at once when it opens. The others keep what they last showed. Outside the
    // overview, each refresh also counts the three categories (with the newest live and expired
    // notification, for Mark All as Read), so the totals stay current.
    //
    // Calls into the client library block, so they run on Qt's thread pool and their results
    // come back to the UI thread as model and property changes; the UI never waits on the socket.
    //
    // In the snap it also starts the daemon when it is not running, and replaces one left over from
    // another version (DaemonLauncher), unless the settings name another socket.
    //
    // Names QML sees (properties, signals, invokables) are camelCase, as QML expects.
    class NotificationBackend : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        Q_PROPERTY(bool connected READ connected NOTIFY statusChanged)
        Q_PROPERTY(QString serverVersion READ server_version NOTIFY statusChanged)
        Q_PROPERTY(QString errorMessage READ error_message NOTIFY statusChanged)
        Q_PROPERTY(QString socketPath READ socket_path NOTIFY statusChanged)
        // Whether the app is what starts the daemon at login, so the setting for it applies.
        Q_PROPERTY(bool canStartAtLogin READ can_start_at_login CONSTANT)
        // Whether the app can start itself at login, as a tray icon.
        Q_PROPERTY(bool canShowTrayAtLogin READ can_show_tray_at_login CONSTANT)
        // Live; expired today, yesterday, older; dismissed today, yesterday, older.
        Q_PROPERTY(QQmlListProperty<ncc::app::NotificationSection> overview READ overview CONSTANT)
        Q_PROPERTY(int overviewRows READ overview_rows CONSTANT)
        Q_PROPERTY(ncc::app::NotificationSection* browser READ browser CONSTANT)
        Q_PROPERTY(int browserPage READ browser_page NOTIFY browserPageChanged)  // From 0.
        Q_PROPERTY(int browserPageCount READ browser_page_count NOTIFY browserPageChanged)
        Q_PROPERTY(int pageSize READ page_size CONSTANT)
        Q_PROPERTY(ncc::app::AppsModel* apps READ apps CONSTANT)
        // Totals per category, and unread (live plus expired, for the tray icon), as of the last
        // refresh.
        Q_PROPERTY(int liveCount READ live_count NOTIFY countsChanged)
        Q_PROPERTY(int expiredCount READ expired_count NOTIFY countsChanged)
        Q_PROPERTY(int dismissedCount READ dismissed_count NOTIFY countsChanged)
        Q_PROPERTY(int unreadCount READ unread_count NOTIFY countsChanged)

    private:
        enum class View {
            kOverview,
            kCategory,  // The browser, showing a category.
            kApps,
            kApp,  // The browser, showing one app.
        };

        QTimer poll_timer;
        DaemonLauncher launcher;
        AutostartFile tray_autostart;
        QList<NotificationSection*> overview_sections;  // Children of this object.
        NotificationSection browser_section;
        AppsModel apps_model;
        int page;
        View view;

        // Creation times of the newest live and expired notifications as of the last refresh (-1:
        // none). Mark All as Read dismisses nothing newer, so a notification that arrived since
        // is never dismissed unseen.
        std::int64_t newest_live;
        std::int64_t newest_expired;
        // When the refresh on screen started (Unix seconds; 0: none yet). Mark All as Read leaves
        // out notifications replaced since (updated_at at or after it).
        std::int64_t shown_as_of;
        int live_total;
        int expired_total;
        int dismissed_total;

        bool request_in_flight;
        bool refresh_pending;  // refresh() was asked for while a request was in flight.
        // Bumped by every local change (dismiss, switching the browser). A refresh that started
        // before the change carries an older value and is discarded, so it cannot bring back a
        // dismissed row or show the previous category.
        std::uint64_t generation;

        bool is_connected;
        QString version;
        QString error;
        QString path;  // Empty when no socket path could be determined; error says why.

        // Re-reads NotificationCenterConfig: socket path, refresh interval and what starts at login.
        void apply_settings();
        // After a failed refresh: starts the daemon if it can't be reached and is ours to start.
        // Returns whether it did.
        bool start_daemon(bool unreachable);
        // Empties all lists (while disconnected their contents are unknown).
        void clear_lists();
        // Recomputes the per-category totals and newest creation times from the overview.
        void count_from_overview();
        // Sets the totals; emits countsChanged if any changed.
        void set_counts(int live, int expired, int dismissed);
        // Runs `work` (returning an error message, empty on success) on the thread pool, then
        // refreshes; failures are reported with actionFailed.
        template <typename Work>
        void run_action(Work work);
        // Starts a KIO job that opens something for the user (on behalf of the focused window);
        // failures are reported with actionFailed.
        void start_job(KJob* job);

    public:
        explicit NotificationBackend(QObject* parent);

        // Un-copyable
        NotificationBackend(const NotificationBackend&) = delete;
        NotificationBackend(NotificationBackend&&) = delete;
        NotificationBackend& operator=(const NotificationBackend&) = delete;

        // Called by the QML engine to create the singleton; the engine owns it.
        static NotificationBackend* create(QQmlEngine* qml_engine, QJSEngine* js_engine);

        bool connected() const;
        QString server_version() const;
        QString error_message() const;
        QString socket_path() const;
        bool can_start_at_login() const;
        bool can_show_tray_at_login() const;
        QQmlListProperty<NotificationSection> overview();
        int overview_rows() const;
        NotificationSection* browser();
        int browser_page() const;
        int browser_page_count() const;
        int page_size() const;
        AppsModel* apps();
        int live_count() const;
        int expired_count() const;
        int dismissed_count() const;
        int unread_count() const;

        // Asks the daemon now instead of waiting for the next poll.
        Q_INVOKABLE void refresh();

        // Shows the overview.
        Q_INVOKABLE void showOverview();

        // Shows a category ("live", "expired", "dismissed") in the browser, optionally one day
        // of it ("today", "yesterday", "older"; empty for all), from its first page.
        Q_INVOKABLE void openCategory(const QString& category, const QString& day);

        // Shows the apps that have notifications.
        Q_INVOKABLE void showApps();

        // Shows every notification of one app in the browser, from its first page.
        Q_INVOKABLE void openApp(const QString& app_name);

        // Shows the browser's page `index` (from 0).
        Q_INVOKABLE void showPage(int index);

        // Marks a notification dismissed. It disappears at once (with an app open, it stays
        // listed as dismissed); if the daemon refuses,
        // actionFailed is emitted and the next refresh brings it back. The daemon is told the
        // updated_at shown, so if the app replaced the notification since, it is not dismissed
        // (the refresh shows the new content).
        Q_INVOKABLE void dismiss(qint64 id);

        // Dismisses every unread notification of a category ("live" or "expired"; empty for
        // both), optionally of one day of it, including ones on pages not shown, up to the newest
        // as of the last refresh. The daemon closes the popups still showing.
        Q_INVOKABLE void markAllRead(const QString& category, const QString& day);

        // Deletes all dismissed notifications on the daemon. Cannot be undone; the UI asks first.
        Q_INVOKABLE void clearHistory();

        // With an app open: dismisses all its unread notifications as of the last refresh,
        // including ones on other pages; they stay listed, as dismissed.
        Q_INVOKABLE void markAppRead();

        // With an app open: deletes its dismissed notifications. Cannot be undone; the UI asks first.
        Q_INVOKABLE void clearAppHistory();

        // Opens what a listed notification is about (click_target()): its file or web page, or
        // else the app that sent it (started, or raised if the app does that when started
        // again). Failures are reported with actionFailed.
        Q_INVOKABLE void open(qint64 id);

        // Opens a link from a notification's body, if it is a web link (openable_url()).
        Q_INVOKABLE void openLink(const QString& url);

    Q_SIGNALS:
        void statusChanged();
        void browserPageChanged();
        void countsChanged();
        // A user action failed; message is for the user.
        void actionFailed(const QString& message);
    };

}
