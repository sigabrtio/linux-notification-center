#include "backend/notification_backend.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QDate>
#include <QDateTime>
#include <QFuture>
#include <QGuiApplication>
#include <QProcessEnvironment>
#include <QtConcurrent/QtConcurrentRun>

#include <KApplicationTrader>
#include <KIO/ApplicationLauncherJob>
#include <KIO/JobUiDelegateFactory>
#include <KIO/OpenUrlJob>
#include <KJobWindows>
#include <KLocalizedString>
#include <KService>

#include "backend/click_target.hpp"
#include "backend/markup.hpp"
#include "notification_center_client/client.hpp"
#include "notification_center_client/socket_path.hpp"
#include "notification_center_client/version.hpp"
#include "notification_center_config.h"

// File-local helpers (internal linkage). The functions here run on worker threads: they only
// touch their arguments, and hand back plain values to the UI thread.
namespace {

    // Newest notifications per overview section.
    constexpr int kOverviewRows = 10;
    // Notifications per browser page.
    constexpr int kBrowserPageSize = 50;

    // The categories, in the order their counts are fetched.
    constexpr const char* kCategories[] = {"live", "expired", "dismissed"};

    // The overview's sections, in display order.
    struct SectionKey {
        const char* category;
        const char* day;
    };
    constexpr SectionKey kOverview[] = {
        {"live", ""},           {"expired", "today"},       {"expired", "yesterday"}, {"expired", "older"},
        {"dismissed", "today"}, {"dismissed", "yesterday"}, {"dismissed", "older"},
    };

    ncc::NotificationCenterClient client_for(const std::string& socket_path) {
        return ncc::NotificationCenterClient(socket_path, std::chrono::milliseconds(1000),
                                             std::chrono::milliseconds(3000));
    }

    // One listing request.
    struct Query {
        ncc::NotificationFilter filter;
        std::uint64_t offset = 0;
        std::uint64_t limit = 0;
        std::optional<std::string> app;  // If set: this app's (GET /v1/notifications/{app}).
    };

    struct RefreshOutcome {
        std::uint64_t generation = 0;  // The backend's generation when the refresh started.
        bool ok = false;
        bool unreachable = false;  // Failed because the daemon could not be reached.
        QString version;           // Only fetched when (re)connecting.
        QString error;
        std::vector<ncc::NotificationPage> pages;  // One per query, in order.
        std::vector<ncc::App> apps;                // Only fetched when asked for.
    };

    void fail(RefreshOutcome& outcome, const ncc::Error& error) {
        outcome.unreachable = error.kind == ncc::ErrorKind::kConnection;
        outcome.error = QString::fromStdString(error.message);
    }

    RefreshOutcome fetch(const std::string& socket_path, std::uint64_t generation, bool want_version, bool want_apps,
                         const std::vector<Query>& queries) {
        const auto client = client_for(socket_path);
        RefreshOutcome outcome;
        outcome.generation = generation;

        if (want_version) {
            const auto ping = client.ping();
            if (!ping.is_ok()) {
                fail(outcome, ping.get_error());
                return outcome;
            }
            outcome.version = QString::fromStdString(ping.get_ok().version);
        }
        for (const Query& query : queries) {
            const auto page = query.app
                                  ? client.list_app_notifications(*query.app, query.filter, query.offset, query.limit)
                                  : client.list_notifications(query.filter, query.offset, query.limit);
            if (!page.is_ok()) {
                fail(outcome, page.get_error());
                return outcome;
            }
            outcome.pages.push_back(page.get_ok());
        }
        if (want_apps) {
            const auto apps = client.list_apps();
            if (!apps.is_ok()) {
                fail(outcome, apps.get_error());
                return outcome;
            }
            outcome.apps = apps.get_ok();
        }
        outcome.ok = true;
        return outcome;
    }

    // Empty on success, otherwise the error message.
    QString dismiss_matching_on_server(const std::string& socket_path, const ncc::NotificationFilter& filter) {
        const auto result = client_for(socket_path).dismiss_matching(filter);
        return result.is_ok() ? QString() : QString::fromStdString(result.get_error().message);
    }

    // Empty on success, otherwise the error message. app_name: only this app's.
    QString delete_dismissed_on_server(const std::string& socket_path, const std::optional<std::string>& app_name) {
        const auto filter = ncc::app::section_filter(QStringLiteral("dismissed"), QString(), QDate::currentDate());
        const auto result = client_for(socket_path).delete_by_status(filter->statuses, app_name);
        return result.is_ok() ? QString() : QString::fromStdString(result.get_error().message);
    }

    // Empty on success, otherwise the error message. updated_at: what the user was shown.
    QString dismiss_on_server(const std::string& socket_path, std::int64_t id, std::optional<std::int64_t> updated_at) {
        const auto result = client_for(socket_path).dismiss(id, updated_at);
        if (result.is_ok()) {
            return QString();
        }
        if (result.get_error().kind == ncc::ErrorKind::kServer && result.get_error().http_status == 409) {
            return QStringLiteral(
                "The notification changed before it could be dismissed; it is shown again with its new content.");
        }
        return QString::fromStdString(result.get_error().message);
    }

    // The app a click opens: by its .desktop file name, else by name (its file name in lower
    // case, then its Name=). Null if none is installed.
    KService::Ptr find_app(const ncc::app::ClickTarget& target) {
        if (!target.desktop_entry.isEmpty()) {
            return KService::serviceByDesktopName(target.desktop_entry);
        }
        if (target.app_name.isEmpty()) {
            return {};
        }
        if (KService::Ptr service = KService::serviceByDesktopName(target.app_name.toLower())) {
            return service;
        }
        const KService::List named = KApplicationTrader::query([&target](const KService::Ptr& service) {
            return service->name().compare(target.app_name, Qt::CaseInsensitive) == 0;
        });
        return named.isEmpty() ? KService::Ptr() : named.first();
    }

    // A list of unread notifications only (live or expired).
    bool is_unread(const ncc::app::NotificationSection& section) {
        return section.category() == QStringLiteral("live") || section.category() == QStringLiteral("expired");
    }

    bool is_unread(ncc::NotificationStatus status) {
        return status == ncc::NotificationStatus::kOpen || status == ncc::NotificationStatus::kExpired;
    }

}  // namespace

ncc::app::NotificationBackend::NotificationBackend(QObject* parent)
    : QObject(parent),
      launcher(QProcessEnvironment::systemEnvironment()),
      tray_autostart(qEnvironmentVariable("NCC_TRAY_AUTOSTART_FILE"), QStringLiteral("Notification Center"),
                     QStringLiteral("notification-center --background")),
      browser_section(QStringLiteral("live"), QString(), this),
      apps_model(this),
      page(0),
      view(View::kOverview),
      newest_live(-1),
      newest_expired(-1),
      shown_as_of(0),
      live_total(0),
      expired_total(0),
      dismissed_total(0),
      request_in_flight(false),
      refresh_pending(false),
      generation(0),
      is_connected(false) {
    for (const SectionKey& key : kOverview) {
        overview_sections.append(
            new NotificationSection(QString::fromLatin1(key.category), QString::fromLatin1(key.day), this));
    }

    connect(&poll_timer, &QTimer::timeout, this, &NotificationBackend::refresh);
    // Emitted when the settings page saves.
    connect(NotificationCenterConfig::self(), &NotificationCenterConfig::configChanged, this,
            &NotificationBackend::apply_settings);
    apply_settings();
    poll_timer.start();
}

ncc::app::NotificationBackend* ncc::app::NotificationBackend::create(QQmlEngine* qml_engine, QJSEngine* js_engine) {
    Q_UNUSED(qml_engine);
    Q_UNUSED(js_engine);
    return new ncc::app::NotificationBackend(nullptr);
}

bool ncc::app::NotificationBackend::connected() const {
    return is_connected;
}

QString ncc::app::NotificationBackend::server_version() const {
    return version;
}

QString ncc::app::NotificationBackend::error_message() const {
    return error;
}

QString ncc::app::NotificationBackend::socket_path() const {
    return path;
}

bool ncc::app::NotificationBackend::can_start_at_login() const {
    return launcher.can_start_at_login();
}

bool ncc::app::NotificationBackend::can_show_tray_at_login() const {
    return tray_autostart.available();
}

QQmlListProperty<ncc::app::NotificationSection> ncc::app::NotificationBackend::overview() {
    // Read-only for QML: the sections are fixed.
    return QQmlListProperty<ncc::app::NotificationSection>(this, &overview_sections);
}

int ncc::app::NotificationBackend::overview_rows() const {
    return kOverviewRows;
}

ncc::app::NotificationSection* ncc::app::NotificationBackend::browser() {
    return &browser_section;
}

int ncc::app::NotificationBackend::browser_page() const {
    return page;
}

int ncc::app::NotificationBackend::browser_page_count() const {
    return std::max(1, (browser_section.total() + kBrowserPageSize - 1) / kBrowserPageSize);
}

int ncc::app::NotificationBackend::page_size() const {
    return kBrowserPageSize;
}

ncc::app::AppsModel* ncc::app::NotificationBackend::apps() {
    return &apps_model;
}

int ncc::app::NotificationBackend::live_count() const {
    return live_total;
}

int ncc::app::NotificationBackend::expired_count() const {
    return expired_total;
}

int ncc::app::NotificationBackend::dismissed_count() const {
    return dismissed_total;
}

int ncc::app::NotificationBackend::unread_count() const {
    return live_total + expired_total;
}

void ncc::app::NotificationBackend::count_from_overview() {
    int live = 0;
    int expired = 0;
    int dismissed = 0;
    newest_live = -1;
    newest_expired = -1;
    for (NotificationSection* section : overview_sections) {
        const std::int64_t newest = section->notifications()->newest_created_at().value_or(-1);
        if (section->category() == QStringLiteral("live")) {
            live += section->total();
            newest_live = std::max(newest_live, newest);
        } else if (section->category() == QStringLiteral("expired")) {
            expired += section->total();
            newest_expired = std::max(newest_expired, newest);
        } else {
            dismissed += section->total();
        }
    }
    set_counts(live, expired, dismissed);
}

void ncc::app::NotificationBackend::set_counts(int live, int expired, int dismissed) {
    if (live != live_total || expired != expired_total || dismissed != dismissed_total) {
        live_total = live;
        expired_total = expired;
        dismissed_total = dismissed;
        Q_EMIT countsChanged();
    }
}

void ncc::app::NotificationBackend::clear_lists() {
    for (NotificationSection* section : overview_sections) {
        section->clear();
    }
    browser_section.clear();
    apps_model.update({});
    count_from_overview();
    Q_EMIT browserPageChanged();
}

void ncc::app::NotificationBackend::apply_settings() {
    const NotificationCenterConfig* config = NotificationCenterConfig::self();
    poll_timer.setInterval(std::chrono::seconds(config->refreshInterval()));
    if (const QString failure = launcher.set_start_at_login(config->startAtLogin()); !failure.isEmpty()) {
        qWarning("Cannot change whether notification-centerd starts at login: %s", qUtf8Printable(failure));
    }

    if (const QString failure = tray_autostart.set_enabled(config->trayAtLogin()); !failure.isEmpty()) {
        qWarning("Cannot change whether the tray icon is shown at login: %s", qUtf8Printable(failure));
    }

    QString new_path;
    QString resolve_error;
    if (!config->socketPath().isEmpty()) {
        new_path = config->socketPath();
    } else {
        const auto resolved = ncc::default_socket_path();
        if (resolved.is_ok()) {
            new_path = QString::fromStdString(resolved.get_ok());
        } else {
            resolve_error = QString::fromStdString(resolved.get_error().message);
        }
    }

    if (new_path != path || new_path.isEmpty()) {
        // A different daemon (or none): forget the old one, and ignore its in-flight answers.
        ++generation;
        path = new_path;
        is_connected = false;
        version.clear();
        error = resolve_error;
        clear_lists();
        Q_EMIT statusChanged();
    }
    refresh();
}

bool ncc::app::NotificationBackend::start_daemon(bool unreachable) {
    // The daemon we start listens on the default socket, not on one named in the settings.
    if (!unreachable || !NotificationCenterConfig::self()->socketPath().isEmpty() || !launcher.start()) {
        return false;
    }
    QTimer::singleShot(std::chrono::seconds(1), this, &NotificationBackend::refresh);  // Sooner than the poll.
    return true;
}

void ncc::app::NotificationBackend::refresh() {
    if (path.isEmpty()) {
        return;
    }
    if (request_in_flight) {
        refresh_pending = true;  // Run again when the current one is done.
        return;
    }
    request_in_flight = true;
    refresh_pending = false;

    // Only the open view. The day ranges are relative to today, so the filters are made afresh
    // each time.
    const QDate today = QDate::currentDate();
    std::vector<Query> queries;
    if (view == View::kOverview) {
        for (const NotificationSection* section : overview_sections) {
            queries.push_back(Query{*ncc::app::section_filter(section->category(), section->day(), today), 0,
                                    static_cast<std::uint64_t>(kOverviewRows), std::nullopt});
        }
    } else {
        if (view == View::kCategory || view == View::kApp) {
            Query browsed{*ncc::app::section_filter(browser_section.category(), browser_section.day(), today),
                          static_cast<std::uint64_t>(page) * kBrowserPageSize,
                          static_cast<std::uint64_t>(kBrowserPageSize), std::nullopt};
            if (view == View::kApp) {
                browsed.app = browser_section.app_name().toStdString();
            }
            queries.push_back(browsed);
        }
        // The sidebar's and tray's totals, and for the unread categories their newest notification
        // (Mark All as Read's cutoff). Limit 0 returns only the count.
        for (const char* category : kCategories) {
            const QString name = QString::fromLatin1(category);
            queries.push_back(Query{*ncc::app::section_filter(name, QString(), today), 0,
                                    name == QStringLiteral("dismissed") ? 0u : 1u, std::nullopt});
        }
    }

    const std::int64_t started = QDateTime::currentSecsSinceEpoch();
    QtConcurrent::run(fetch, path.toStdString(), generation, !is_connected, view == View::kApps, queries)
        // Runs on this object's (the UI) thread; dropped if the backend is destroyed first.
        .then(this, [this, started](const RefreshOutcome& outcome) {
            request_in_flight = false;
            if (outcome.generation != generation || refresh_pending) {
                refresh();  // Stale (started before a local change), or a newer one was asked for.
                return;
            }

            if (outcome.ok) {
                shown_as_of = started;
            }
            // A switch of view bumps the generation, so this is the view that is still open.
            const bool browsing = view == View::kCategory || view == View::kApp;
            if (outcome.ok && view == View::kOverview) {
                for (qsizetype i = 0; i < overview_sections.size(); ++i) {
                    const auto& result = outcome.pages[static_cast<std::size_t>(i)];
                    overview_sections[i]->update(result.notifications, result.total);
                }
                count_from_overview();
            } else if (outcome.ok) {
                // The browsed page (if any) comes first, then the three counts.
                const std::size_t first_count = browsing ? 1 : 0;
                const auto count = [&outcome, first_count](std::size_t i) {
                    return static_cast<int>(
                        std::min<std::uint64_t>(outcome.pages[first_count + i].total, std::numeric_limits<int>::max()));
                };
                set_counts(count(0), count(1), count(2));  // In kCategories' order.
                const auto newest = [&outcome, first_count](std::size_t i) {
                    const auto& rows = outcome.pages[first_count + i].notifications;
                    return rows.empty() ? std::int64_t{-1} : rows.front().created_at;  // Newest first.
                };
                newest_live = newest(0);
                newest_expired = newest(1);
                if (view == View::kApps) {
                    apps_model.update(outcome.apps);
                }
                if (browsing) {
                    const auto& browsed = outcome.pages.front();
                    browser_section.update(browsed.notifications, browsed.total);
                    Q_EMIT browserPageChanged();  // The page count follows the total.
                    if (page > 0 && page >= browser_page_count()) {
                        // Notifications went away, and this page with them: show the last one.
                        showPage(browser_page_count() - 1);
                    }
                }
            } else {
                clear_lists();  // Unknown while disconnected; the page says why.
            }

            const QString new_version =
                outcome.ok ? (outcome.version.isEmpty() ? version : outcome.version) : QString();
            const QString new_error =
                start_daemon(outcome.unreachable) ? i18nc("@info", "Starting the background service…") : outcome.error;
            if (outcome.ok == is_connected && new_version == version && new_error == error) {
                return;  // Nothing changed: don't make QML re-evaluate bindings every poll.
            }
            is_connected = outcome.ok;
            version = new_version;
            error = new_error;
            Q_EMIT statusChanged();
            if (is_connected && version != QString::fromStdString(std::string(ncc::version())) &&
                NotificationCenterConfig::self()->socketPath().isEmpty()) {
                launcher.replace();  // The next refreshes fail until the new daemon is up.
            }
        });
}

void ncc::app::NotificationBackend::showOverview() {
    if (view == View::kOverview) {
        return;
    }
    ++generation;  // Answers for the browser are no use now.
    view = View::kOverview;
    refresh();
}

void ncc::app::NotificationBackend::showApps() {
    if (view == View::kApps) {
        return;
    }
    ++generation;  // Answers for the previous view are no use now.
    view = View::kApps;
    refresh();
}

void ncc::app::NotificationBackend::openApp(const QString& app_name) {
    ++generation;
    view = View::kApp;
    browser_section.set_filter(QStringLiteral("all"), QString(), app_name);
    page = 0;
    Q_EMIT browserPageChanged();
    refresh();
}

void ncc::app::NotificationBackend::openCategory(const QString& category, const QString& day) {
    if (!ncc::app::section_filter(category, day, QDate::currentDate())) {
        return;  // Unknown category or day.
    }
    ++generation;  // Answers for the previous view are no use now.
    view = View::kCategory;
    browser_section.set_filter(category, day, QString());
    page = 0;
    Q_EMIT browserPageChanged();
    refresh();
}

void ncc::app::NotificationBackend::showPage(int index) {
    const int clamped = std::clamp(index, 0, browser_page_count() - 1);
    if (clamped == page) {
        return;
    }
    ++generation;
    page = clamped;
    Q_EMIT browserPageChanged();
    refresh();
}

template <typename Work>
void ncc::app::NotificationBackend::run_action(Work work) {
    QtConcurrent::run(std::move(work)).then(this, [this](const QString& failure) {
        // A refresh that started while the action was in flight may predate it on the server
        // too: discard it as well.
        ++generation;
        if (!failure.isEmpty()) {
            Q_EMIT actionFailed(failure);
        }
        refresh();  // Either way, sync with the daemon.
    });
}

void ncc::app::NotificationBackend::dismiss(qint64 id) {
    if (path.isEmpty()) {
        return;
    }
    if (view == View::kApp) {
        // Every status is listed here: the row stays, now dismissed.
        const ncc::Notification* shown = browser_section.notifications()->find(id);
        if (shown == nullptr || !is_unread(shown->status)) {
            return;
        }
        const ncc::NotificationStatus status = shown->status;
        const std::optional<std::int64_t> updated_at = shown->updated_at;
        ++generation;
        browser_section.notifications()->set_status(id, ncc::NotificationStatus::kDismissed);
        if (status == ncc::NotificationStatus::kOpen) {
            set_counts(std::max(0, live_total - 1), expired_total, dismissed_total + 1);
        } else {
            set_counts(live_total, std::max(0, expired_total - 1), dismissed_total + 1);
        }
        run_action(
            [socket = path.toStdString(), id, updated_at]() { return dismiss_on_server(socket, id, updated_at); });
        return;
    }
    // What the user was shown, before the row goes.
    std::optional<std::int64_t> updated_at = browser_section.notifications()->updated_at_of(id);
    for (NotificationSection* section : overview_sections) {
        if (!updated_at) {
            updated_at = section->notifications()->updated_at_of(id);
        }
    }
    ++generation;
    // The category it leaves, from whichever list shows it.
    QString category;
    for (NotificationSection* section : overview_sections) {
        if (section->remove(id)) {
            category = section->category();
        }
    }
    if (browser_section.remove(id)) {
        category = browser_section.category();
    }
    if (category == QStringLiteral("live")) {
        set_counts(std::max(0, live_total - 1), expired_total, dismissed_total + 1);
    } else if (category == QStringLiteral("expired")) {
        set_counts(live_total, std::max(0, expired_total - 1), dismissed_total + 1);
    }
    run_action([socket = path.toStdString(), id, updated_at]() { return dismiss_on_server(socket, id, updated_at); });
}

void ncc::app::NotificationBackend::markAllRead(const QString& category, const QString& day) {
    if (path.isEmpty() ||
        (category != QStringLiteral("live") && category != QStringLiteral("expired") && !category.isEmpty())) {
        return;
    }
    const QString filter_category = category.isEmpty() ? QStringLiteral("live") : category;
    auto filter = ncc::app::section_filter(filter_category, day, QDate::currentDate());
    if (!filter) {
        return;  // Unknown day.
    }
    std::int64_t newest = filter_category == QStringLiteral("live") ? newest_live : newest_expired;
    if (category.isEmpty()) {
        filter->statuses = {ncc::NotificationStatus::kOpen, ncc::NotificationStatus::kExpired};
        newest = std::max(newest_live, newest_expired);
    }
    if (newest < 0 || shown_as_of == 0) {
        return;  // Nothing unread as of the last refresh: nothing the user has seen to dismiss.
    }
    // Up to the newest as of the last refresh, within the day's range if any, and none replaced
    // since that refresh began.
    filter->created_at_lt = std::min(filter->created_at_lt.value_or(newest + 1), newest + 1);
    filter->updated_at_lt = shown_as_of;

    // Off the screen at once; the refresh after the daemon answers settles the counts.
    ++generation;
    const auto covered = [&category, &day](const NotificationSection& section) {
        return is_unread(section) && (category.isEmpty() || section.category() == category) &&
               (day.isEmpty() || section.day() == day);
    };
    for (NotificationSection* section : overview_sections) {
        if (covered(*section)) {
            section->clear();
        }
    }
    if (covered(browser_section)) {
        browser_section.clear();
    }
    run_action(
        [socket = path.toStdString(), filter = *filter]() { return dismiss_matching_on_server(socket, filter); });
}

void ncc::app::NotificationBackend::clearHistory() {
    if (path.isEmpty()) {
        return;
    }
    ++generation;
    for (NotificationSection* section : overview_sections) {
        if (!is_unread(*section)) {
            section->clear();
        }
    }
    if (!is_unread(browser_section)) {
        browser_section.clear();
    }
    set_counts(live_total, expired_total, 0);
    run_action([socket = path.toStdString()]() { return delete_dismissed_on_server(socket, std::nullopt); });
}

void ncc::app::NotificationBackend::markAppRead() {
    if (path.isEmpty() || view != View::kApp || shown_as_of == 0) {
        return;
    }
    // This app's unread notifications as of the last refresh: none that arrived or was replaced
    // since it began.
    const ncc::NotificationFilter filter{{ncc::NotificationStatus::kOpen, ncc::NotificationStatus::kExpired},
                                         std::nullopt,
                                         shown_as_of,
                                         shown_as_of,
                                         browser_section.app_name().toStdString()};
    ++generation;
    NotificationModel* rows = browser_section.notifications();
    for (const std::int64_t id : rows->ids()) {
        const ncc::Notification* row = rows->find(id);
        if (row != nullptr && is_unread(row->status)) {
            rows->set_status(id, ncc::NotificationStatus::kDismissed);
        }
    }
    run_action([socket = path.toStdString(), filter]() { return dismiss_matching_on_server(socket, filter); });
}

void ncc::app::NotificationBackend::clearAppHistory() {
    if (path.isEmpty() || view != View::kApp) {
        return;
    }
    ++generation;
    NotificationModel* rows = browser_section.notifications();
    int removed = 0;
    for (const std::int64_t id : rows->ids()) {
        const ncc::Notification* row = rows->find(id);
        if (row != nullptr && !is_unread(row->status) && browser_section.remove(id)) {
            ++removed;
        }
    }
    set_counts(live_total, expired_total, std::max(0, dismissed_total - removed));
    run_action([socket = path.toStdString(), app = browser_section.app_name().toStdString()]() {
        return delete_dismissed_on_server(socket, app);
    });
}

void ncc::app::NotificationBackend::open(qint64 id) {
    const ncc::Notification* notification = browser_section.notifications()->find(id);
    for (NotificationSection* section : overview_sections) {
        if (notification == nullptr) {
            notification = section->notifications()->find(id);
        }
    }
    if (notification == nullptr) {
        return;
    }
    const ClickTarget target = click_target(*notification);
    KJob* job = nullptr;
    if (target.url.isValid()) {
        auto* open_url = new KIO::OpenUrlJob(target.url);
        // A downloaded program is shown or offered to an app, never run.
        open_url->setRunExecutables(false);
        job = open_url;
    } else {
        const KService::Ptr app = find_app(target);
        if (!app) {
            Q_EMIT actionFailed(i18nc("@info %1 is an app name", "Could not find the app “%1” to open.",
                                      QString::fromStdString(notification->app_name)));
            return;
        }
        job = new KIO::ApplicationLauncherJob(app);
    }
    start_job(job);
}

void ncc::app::NotificationBackend::openLink(const QString& url) {
    const QUrl link = openable_url(url, false);
    if (!link.isValid()) {
        return;  // body_markup() keeps no other links.
    }
    auto* job = new KIO::OpenUrlJob(link);
    job->setRunExecutables(false);
    start_job(job);
}

void ncc::app::NotificationBackend::start_job(KJob* job) {
    // Prompts (which app opens a file type) as dialogs; errors are reported here instead.
    job->setUiDelegate(KIO::createDefaultJobUiDelegate(KJobUiDelegate::AutoHandlingDisabled, nullptr));
    // The window the click came from: on Wayland, the opened app may only come to the front
    // with an activation token asked for on behalf of the focused window.
    KJobWindows::setWindow(job, QGuiApplication::focusWindow());
    connect(job, &KJob::result, this, [this](KJob* finished) {
        if (finished->error() != 0) {
            Q_EMIT actionFailed(finished->errorString());
        }
    });
    job->start();
}
