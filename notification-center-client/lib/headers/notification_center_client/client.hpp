#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "notification_center_client/models.hpp"

namespace ncc {

    // Talks to notification-centerd's HTTP/JSON API over its Unix socket.
    //
    // Every call opens its own connection, so one client may be used from several threads at once
    // and keeps working across server restarts. Calls block until the server answers or a timeout
    // passes; a UI should call them off its main thread.
    //
    // No call throws: failures come back as ncc::Error (see ErrorKind).
    class NotificationCenterClient {
    private:
        std::string socket_path;
        std::chrono::milliseconds connect_timeout;
        std::chrono::milliseconds read_timeout;

        // GETs a listing path and reads its page and X-Total-Count.
        cgrapht::Result<NotificationPage, Error> list_page(const std::string& path) const;
    public:
        // socket_path: usually the value of default_socket_path().
        // connect_timeout / read_timeout: how long to wait for the connection, and for each response.
        NotificationCenterClient(const std::string& socket_path,
                                 std::chrono::milliseconds connect_timeout,
                                 std::chrono::milliseconds read_timeout);

        [[nodiscard]] const std::string& endpoint() const;

        // GET /v1/ping
        cgrapht::Result<ServerInfo, Error> ping() const;

        // GET /v1/notifications?status=a,b&created_at_gte=...&created_at_lt=...&app_name=...&offset=...&limit=...
        // One page of the notifications the filter matches, newest first, each with its status
        // history, and how many match in all (the X-Total-Count header).
        // limit must be 1000 or less (the server rejects more with ErrorKind::kServer, HTTP 400).
        cgrapht::Result<NotificationPage, Error> list_notifications(const NotificationFilter& filter,
                                                                    std::uint64_t offset,
                                                                    std::uint64_t limit) const;

        // GET /v1/notifications/{app_name}?status=...&offset=...&limit=...
        // list_notifications for one app (its app_name, URL-encoded into the path; the filter's
        // own app_name is ignored). Empty statuses: all of them.
        cgrapht::Result<NotificationPage, Error> list_app_notifications(const std::string& app_name,
                                                                        const NotificationFilter& filter,
                                                                        std::uint64_t offset,
                                                                        std::uint64_t limit) const;

        // GET /v1/apps. Every app that has sent notifications, alphabetical (ignoring case), with
        // its icon and counts; apps whose history was cleared are included, with total 0.
        cgrapht::Result<std::vector<App>, Error> list_apps() const;

        // POST /v1/notifications/{id}/dismiss?updated_at=T. An unread notification becomes
        // DISMISSED (others stay as they are) and the server closes its popup if it is still
        // showing. Pass the updated_at the user saw: if the app has replaced the notification
        // since, nothing changes and the result is ErrorKind::kServer, HTTP 409 (nullopt: no
        // check). An unknown id is ErrorKind::kServer, HTTP 404.
        cgrapht::Result<Empty, Error> dismiss(std::int64_t id, std::optional<std::int64_t> updated_at) const;

        // POST /v1/notifications/dismiss?status=a,b&created_at_gte=...&created_at_lt=...&updated_at_lt=...
        // Dismisses every unread notification the filter matches, in one transaction, closing the
        // popups still showing, and returns how many. Empty statuses: OPEN and EXPIRED; any other
        // status is refused (ErrorKind::kServer, HTTP 400). Set created_at_lt just past the newest
        // notification shown, and updated_at_lt to the time of the last refresh, so one that
        // arrived or was replaced since is not dismissed unseen.
        cgrapht::Result<std::uint64_t, Error> dismiss_matching(const NotificationFilter& filter) const;

        // PATCH /v1/notifications. Sets each listed notification to its status, all in one go (the
        // server applies the whole batch or none of it), and returns how many changed status.
        // Unknown ids are ignored. At most 1000 updates (the server rejects more with HTTP 400).
        // If any entry's updated_at is stale, nothing changes: ErrorKind::kServer, HTTP 409.
        cgrapht::Result<std::uint64_t, Error> batch_update_status(const std::vector<StatusUpdate>& updates) const;

        // DELETE /v1/notifications?status=a,b&app_name=A. Deletes every notification with any of
        // these statuses (only app_name's, if set), with its history, and returns how many. Cannot
        // be undone. The server refuses OPEN and EXPIRED (unread) and an empty list with HTTP 400.
        cgrapht::Result<std::uint64_t, Error> delete_by_status(const std::vector<NotificationStatus>& statuses,
                                                               const std::optional<std::string>& app_name) const;
    };

}
