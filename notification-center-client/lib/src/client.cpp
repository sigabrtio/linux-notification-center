#include "notification_center_client/client.hpp"

#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>

// File-local helpers (internal linkage).
namespace {

    ncc::Error error(ncc::ErrorKind kind, int http_status, std::string message) {
        return ncc::Error{kind, http_status, std::move(message)};
    }

    httplib::Client connect_to(const std::string& socket_path, std::chrono::milliseconds connect_timeout,
                               std::chrono::milliseconds read_timeout) {
        httplib::Client client(socket_path);
        client.set_address_family(AF_UNIX);
        client.set_connection_timeout(connect_timeout);
        client.set_read_timeout(read_timeout);
        client.set_write_timeout(read_timeout);
        client.set_keep_alive(false);  // One request per connection; see the class comment.
        return client;
    }

    ncc::Error connection_error(const std::string& socket_path, httplib::Error cause) {
        struct stat st{};
        if (::stat(socket_path.c_str(), &st) != 0) {
            return error(ncc::ErrorKind::kConnection, 0,
                         "no server socket at " + socket_path + " (is notification-centerd running?)");
        }
        return error(ncc::ErrorKind::kConnection, 0,
                     "cannot talk to the server at " + socket_path + ": " + httplib::to_string(cause));
    }

    // nullopt if the response arrived with the expected status, otherwise the error to report.
    std::optional<ncc::Error> unexpected_response(const httplib::Result& response, const std::string& socket_path,
                                                  int expected_status) {
        if (!response) {
            return connection_error(socket_path, response.error());
        }
        if (response->status == expected_status) {
            return std::nullopt;
        }
        // Errors from the server carry {"error": "..."}; fall back to the status line if not.
        const nlohmann::json body = nlohmann::json::parse(response->body, nullptr, false);
        if (body.is_object() && body.contains("error") && body["error"].is_string()) {
            return error(ncc::ErrorKind::kServer, response->status, body["error"].get<std::string>());
        }
        return error(ncc::ErrorKind::kServer, response->status,
                     "HTTP " + std::to_string(response->status) + " " + httplib::status_message(response->status));
    }

    // Parses a JSON body, or returns a protocol error.
    std::optional<nlohmann::json> parse_body(const httplib::Result& response, ncc::Error& failure) {
        nlohmann::json body = nlohmann::json::parse(response->body, nullptr, false);
        if (body.is_discarded()) {
            failure = error(ncc::ErrorKind::kProtocol, response->status, "the server sent invalid JSON");
            return std::nullopt;
        }
        return body;
    }

    // Reads one notification object; throws nlohmann::json::exception or std::invalid_argument if malformed.
    ncc::Notification notification_from_json(const nlohmann::json& object) {
        ncc::Notification n;
        n.id = object.at("id").get<std::int64_t>();
        const auto dbus_id = object.at("dbus_id").get<std::int64_t>();
        if (dbus_id < 0 || dbus_id > std::numeric_limits<std::uint32_t>::max()) {
            throw std::invalid_argument("dbus_id out of range: " + std::to_string(dbus_id));
        }
        n.dbus_id = static_cast<std::uint32_t>(dbus_id);
        n.app_name = object.at("app_name").get<std::string>();
        n.summary = object.at("summary").get<std::string>();
        n.body = object.at("body").get<std::string>();
        n.created_at = object.at("created_at").get<std::int64_t>();
        const auto status = ncc::status_from_string(object.at("status").get<std::string>());
        if (!status) {
            throw std::invalid_argument("unknown status: " + object.at("status").get<std::string>());
        }
        n.status = *status;
        // Optional, so a client also works with a daemon older than these fields.
        n.app_icon = object.value("app_icon", std::string());
        n.desktop_entry = object.value("desktop_entry", std::string());
        n.updated_at = object.value("updated_at", n.created_at);
        const auto hints = object.value("hints", nlohmann::json::object());
        if (hints.is_object()) {
            const auto urls = hints.find("x-kde-urls");
            if (urls != hints.end() && urls->is_array()) {
                for (const auto& url : *urls) {
                    if (url.is_string()) {
                        n.urls.push_back(url.get<std::string>());
                    }
                }
            }
        }
        for (const auto& change : object.value("status_history", nlohmann::json::array())) {
            const auto changed = ncc::status_from_string(change.at("status").get<std::string>());
            if (!changed) {
                throw std::invalid_argument("unknown status in history: " + change.at("status").get<std::string>());
            }
            n.status_history.push_back(ncc::StatusChange{*changed, change.at("changed_at").get<std::int64_t>()});
        }
        return n;
    }

    // Reads {"<key>": <non-negative integer>} from a 200 response.
    cgrapht::Result<std::uint64_t, ncc::Error> count_from(const httplib::Result& response, const char* key) {
        ncc::Error failure{};
        const auto body = parse_body(response, failure);
        if (!body) {
            return cgrapht::Result<std::uint64_t, ncc::Error>::error(std::move(failure));
        }
        if (!body->is_object() || !body->contains(key) || !(*body)[key].is_number_unsigned()) {
            return cgrapht::Result<std::uint64_t, ncc::Error>::error(
                error(ncc::ErrorKind::kProtocol, response->status, std::string("expected {\"") + key + "\": count}"));
        }
        return cgrapht::Result<std::uint64_t, ncc::Error>::success((*body)[key].get<std::uint64_t>());
    }

    // Percent-encodes everything but RFC 3986's unreserved characters, for a path segment or a
    // query value ("Telegram Desktop" -> "Telegram%20Desktop", "a/b" -> "a%2Fb").
    std::string url_encode(const std::string& text) {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string encoded;
        for (const unsigned char c : text) {
            if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
                encoded += static_cast<char>(c);
            } else {
                encoded += '%';
                encoded += kHex[c >> 4];
                encoded += kHex[c & 0x0F];
            }
        }
        return encoded;
    }

    // "open,expired" for ?status=.
    std::string query_value(const std::vector<ncc::NotificationStatus>& statuses) {
        std::string value;
        for (const ncc::NotificationStatus status : statuses) {
            std::string name(ncc::to_string(status));
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            value += (value.empty() ? "" : ",") + name;
        }
        return value;
    }

    // "&status=a,b&created_at_gte=..&created_at_lt=..", each part only if set.
    std::string filter_query(const ncc::NotificationFilter& filter) {
        std::string query;
        if (!filter.statuses.empty()) {
            query += "&status=" + query_value(filter.statuses);
        }
        if (filter.created_at_gte) {
            query += "&created_at_gte=" + std::to_string(*filter.created_at_gte);
        }
        if (filter.created_at_lt) {
            query += "&created_at_lt=" + std::to_string(*filter.created_at_lt);
        }
        if (filter.updated_at_lt) {
            query += "&updated_at_lt=" + std::to_string(*filter.updated_at_lt);
        }
        if (filter.app_name) {
            query += "&app_name=" + url_encode(*filter.app_name);
        }
        return query;
    }

}  // namespace

ncc::NotificationCenterClient::NotificationCenterClient(const std::string& socket_path,
                                                        std::chrono::milliseconds connect_timeout,
                                                        std::chrono::milliseconds read_timeout)
    : socket_path(socket_path), connect_timeout(connect_timeout), read_timeout(read_timeout) {}

const std::string& ncc::NotificationCenterClient::endpoint() const {
    return socket_path;
}

cgrapht::Result<ncc::ServerInfo, ncc::Error> ncc::NotificationCenterClient::ping() const {
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const auto response = client.Get("/v1/ping");
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<ncc::ServerInfo, ncc::Error>::error(std::move(*failure));
    }

    ncc::Error failure{};
    const auto body = parse_body(response, failure);
    if (!body) {
        return cgrapht::Result<ncc::ServerInfo, ncc::Error>::error(std::move(failure));
    }
    try {
        ncc::ServerInfo info{body->at("status").get<std::string>(), body->at("version").get<std::string>()};
        return cgrapht::Result<ncc::ServerInfo, ncc::Error>::success(std::move(info));
    } catch (const nlohmann::json::exception& e) {
        return cgrapht::Result<ncc::ServerInfo, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, std::string("unexpected ping response: ") + e.what()));
    }
}

cgrapht::Result<ncc::NotificationPage, ncc::Error> ncc::NotificationCenterClient::list_notifications(
    const ncc::NotificationFilter& filter, std::uint64_t offset, std::uint64_t limit) const {
    return list_page("/v1/notifications?offset=" + std::to_string(offset) + "&limit=" + std::to_string(limit) +
                     filter_query(filter));
}

cgrapht::Result<ncc::NotificationPage, ncc::Error> ncc::NotificationCenterClient::list_app_notifications(
    const std::string& app_name, const ncc::NotificationFilter& filter, std::uint64_t offset,
    std::uint64_t limit) const {
    if (app_name.empty()) {
        // An app that gave no name can't be named in the path: use the query parameter.
        ncc::NotificationFilter unnamed_app = filter;
        unnamed_app.app_name = app_name;
        return list_notifications(unnamed_app, offset, limit);
    }
    ncc::NotificationFilter without_app = filter;
    without_app.app_name.reset();  // The path names the app.
    return list_page("/v1/notifications/" + url_encode(app_name) + "?offset=" + std::to_string(offset) +
                     "&limit=" + std::to_string(limit) + filter_query(without_app));
}

cgrapht::Result<std::vector<ncc::App>, ncc::Error> ncc::NotificationCenterClient::list_apps() const {
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const auto response = client.Get("/v1/apps");
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<std::vector<ncc::App>, ncc::Error>::error(std::move(*failure));
    }
    ncc::Error failure{};
    const auto body = parse_body(response, failure);
    if (!body) {
        return cgrapht::Result<std::vector<ncc::App>, ncc::Error>::error(std::move(failure));
    }
    if (!body->is_array()) {
        return cgrapht::Result<std::vector<ncc::App>, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, "expected a JSON array of apps"));
    }
    std::vector<ncc::App> apps;
    try {
        for (const auto& object : *body) {
            apps.push_back(
                ncc::App{object.at("app_name").get<std::string>(), object.value("app_icon", std::string()),
                         object.value("desktop_entry", std::string()), object.value("first_seen_at", std::int64_t{0}),
                         object.value("last_seen_at", std::int64_t{0}), object.at("total").get<std::uint64_t>(),
                         object.at("open").get<std::uint64_t>(), object.at("expired").get<std::uint64_t>()});
        }
    } catch (const nlohmann::json::exception& e) {
        return cgrapht::Result<std::vector<ncc::App>, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, std::string("malformed app: ") + e.what()));
    }
    return cgrapht::Result<std::vector<ncc::App>, ncc::Error>::success(std::move(apps));
}

cgrapht::Result<ncc::NotificationPage, ncc::Error> ncc::NotificationCenterClient::list_page(
    const std::string& path) const {
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const auto response = client.Get(path);
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<ncc::NotificationPage, ncc::Error>::error(std::move(*failure));
    }

    ncc::Error failure{};
    const auto body = parse_body(response, failure);
    if (!body) {
        return cgrapht::Result<ncc::NotificationPage, ncc::Error>::error(std::move(failure));
    }
    if (!body->is_array()) {
        return cgrapht::Result<ncc::NotificationPage, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, "expected a JSON array of notifications"));
    }
    std::uint64_t total = 0;
    const std::string total_text = response->get_header_value("X-Total-Count");
    const auto [end, ec] = std::from_chars(total_text.data(), total_text.data() + total_text.size(), total);
    if (total_text.empty() || ec != std::errc() || end != total_text.data() + total_text.size()) {
        return cgrapht::Result<ncc::NotificationPage, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, "missing or malformed X-Total-Count (daemon too old?)"));
    }

    ncc::NotificationPage page;
    page.total = total;
    page.notifications.reserve(body->size());
    try {
        for (const auto& object : *body) {
            page.notifications.push_back(notification_from_json(object));
        }
    } catch (const std::exception& e) {
        return cgrapht::Result<ncc::NotificationPage, ncc::Error>::error(
            error(ncc::ErrorKind::kProtocol, response->status, std::string("malformed notification: ") + e.what()));
    }
    return cgrapht::Result<ncc::NotificationPage, ncc::Error>::success(std::move(page));
}

cgrapht::Result<ncc::Empty, ncc::Error> ncc::NotificationCenterClient::dismiss(
    std::int64_t id, std::optional<std::int64_t> updated_at) const {
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const std::string check = updated_at ? "?updated_at=" + std::to_string(*updated_at) : "";
    const auto response = client.Post("/v1/notifications/" + std::to_string(id) + "/dismiss" + check);
    if (auto failure = unexpected_response(response, socket_path, 204)) {
        return cgrapht::Result<ncc::Empty, ncc::Error>::error(std::move(*failure));
    }
    return cgrapht::Result<ncc::Empty, ncc::Error>::success(ncc::Empty{});
}

cgrapht::Result<std::uint64_t, ncc::Error> ncc::NotificationCenterClient::dismiss_matching(
    const ncc::NotificationFilter& filter) const {
    const std::string query = filter_query(filter);
    const std::string path =
        "/v1/notifications/dismiss" + (query.empty() ? "" : "?" + query.substr(1));  // Drop the first '&'.
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const auto response = client.Post(path, "", "text/plain");
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<std::uint64_t, ncc::Error>::error(std::move(*failure));
    }
    return count_from(response, "dismissed");
}

cgrapht::Result<std::uint64_t, ncc::Error> ncc::NotificationCenterClient::batch_update_status(
    const std::vector<ncc::StatusUpdate>& updates) const {
    nlohmann::json request = nlohmann::json::array();
    for (const ncc::StatusUpdate& update : updates) {
        nlohmann::json entry = {{"notification_id", update.notification_id}, {"status", ncc::to_string(update.status)}};
        if (update.updated_at) {
            entry["updated_at"] = *update.updated_at;
        }
        request.push_back(std::move(entry));
    }
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const auto response = client.Patch("/v1/notifications", request.dump(), "application/json");
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<std::uint64_t, ncc::Error>::error(std::move(*failure));
    }
    return count_from(response, "updated");
}

cgrapht::Result<std::uint64_t, ncc::Error> ncc::NotificationCenterClient::delete_by_status(
    const std::vector<ncc::NotificationStatus>& statuses, const std::optional<std::string>& app_name) const {
    auto client = connect_to(socket_path, connect_timeout, read_timeout);
    const std::string app = app_name ? "&app_name=" + url_encode(*app_name) : "";
    const auto response = client.Delete("/v1/notifications?status=" + query_value(statuses) + app);
    if (auto failure = unexpected_response(response, socket_path, 200)) {
        return cgrapht::Result<std::uint64_t, ncc::Error>::error(std::move(*failure));
    }
    return count_from(response, "deleted");
}
