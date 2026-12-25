#include "notification_center/notification.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glog/logging.h>
#include <nlohmann/json.hpp>

#include "notification_center/desktop_file.hpp"

// File-local helpers (internal linkage).
namespace {

    constexpr const char* kNotificationsName = "org.freedesktop.Notifications";
    constexpr const char* kNotificationsInterface = "org.freedesktop.Notifications";

    // What the portal calls on the desktop. Not the interface apps call on the portal
    // (org.freedesktop.portal.Notification): each notification passes through both, and only this one
    // names the app.
    constexpr const char* kPortalInterface = "org.freedesktop.impl.portal.Notification";

    // Notify calls whose reply has not arrived yet. Bounds memory if replies are never seen.
    constexpr std::size_t kMaxPendingCalls = 1024;

    struct BusUnref {
        void operator()(sd_bus* bus) const { sd_bus_flush_close_unref(bus); }
    };
    using BusPtr = std::unique_ptr<sd_bus, BusUnref>;

    struct MessageUnref {
        void operator()(sd_bus_message* message) const { sd_bus_message_unref(message); }
    };
    using MessagePtr = std::unique_ptr<sd_bus_message, MessageUnref>;

    void check(int r, const char* what) {
        if (r < 0) {
            throw std::runtime_error(std::string(what) + " failed: " + std::strerror(-r));
        }
    }

    std::string session_bus_address() {
        if (const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS"); address != nullptr && *address != '\0') {
            return address;
        }
        if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR"); runtime_dir != nullptr && *runtime_dir != '\0') {
            return std::string("unix:path=") + runtime_dir + "/bus";
        }
        throw std::runtime_error("no session bus: neither DBUS_SESSION_BUS_ADDRESS nor XDG_RUNTIME_DIR is set");
    }

    // Turns the connection into a monitor that receives copies of the messages matching these rules.
    // After this the connection can no longer send messages.
    void become_monitor(sd_bus* bus, const nc::MonitorConfig& config) {
        // Never left empty (MonitorConfig always has a source): no rules would mean every message.
        std::vector<std::string> rules;
        if (config.uses(nc::NotificationSource::kNotify)) {
            // New notifications: the call carries the content...
            rules.push_back(std::string("type='method_call',interface='") + kNotificationsInterface +
                            "',member='Notify'");
            // ...and the server's reply carries the id it assigned.
            rules.push_back(std::string("type='method_return',sender='") + kNotificationsName + "'");
            // Failed calls, so their pending entries can be dropped.
            rules.push_back(std::string("type='error',sender='") + kNotificationsName + "'");
            // A notification went away (timed out, dismissed, closed by the app).
            rules.push_back(std::string("type='signal',interface='") + kNotificationsInterface +
                            "',member='NotificationClosed'");
        }
        if (config.uses(nc::NotificationSource::kPortal)) {
            // The reply carries nothing, and nothing reports a close.
            rules.push_back(std::string("type='method_call',interface='") + kPortalInterface +
                            "',member='AddNotification'");
        }
        std::vector<char*> strv;
        for (const auto& rule : rules) {
            strv.push_back(const_cast<char*>(rule.c_str()));
        }
        strv.push_back(nullptr);

        sd_bus_message* raw = nullptr;
        check(sd_bus_message_new_method_call(bus, &raw, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                             "org.freedesktop.DBus.Monitoring", "BecomeMonitor"),
              "creating BecomeMonitor call");
        MessagePtr call(raw);
        check(sd_bus_message_append_strv(call.get(), strv.data()), "appending match rules");
        check(sd_bus_message_append(call.get(), "u", 0u), "appending flags");

        sd_bus_error error = SD_BUS_ERROR_NULL;
        const int r = sd_bus_call(bus, call.get(), 0, &error, nullptr);
        if (r < 0) {
            std::string message =
                std::string("BecomeMonitor failed: ") + (error.message ? error.message : std::strerror(-r));
            sd_bus_error_free(&error);
            throw std::runtime_error(message);
        }
    }

    std::int64_t now_epoch_seconds() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    // Containers deeper than this in a hint are cut off (a hint is data from any app on the bus).
    constexpr int kMaxHintDepth = 16;

    // Thrown when a hint cannot be read; the hints read so far are kept.
    struct MalformedValue {};

    void read_or_throw(int r) {
        if (r < 0) {
            throw MalformedValue{};
        }
    }

    // Reads the next complete value of a message as JSON: numbers and strings as themselves,
    // arrays and structs as arrays, dicts as objects (keys as text), and byte arrays (e.g.
    // image-data pixels) as {"bytes": size}, since they can be megabytes.
    nlohmann::json read_value(sd_bus_message* message, int depth) {
        char type = 0;
        const char* contents = nullptr;
        if (depth > kMaxHintDepth || sd_bus_message_peek_type(message, &type, &contents) <= 0) {
            throw MalformedValue{};
        }
        switch (type) {
            case 'y': {
                std::uint8_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'b': {
                int v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v != 0;
            }
            case 'n': {
                std::int16_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'q': {
                std::uint16_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'i': {
                std::int32_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'u': {
                std::uint32_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'x': {
                std::int64_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 't': {
                std::uint64_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'd': {
                double v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'h': {
                int v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return "fd";
            }
            case 's':
            case 'o':
            case 'g': {
                const char* v = nullptr;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v != nullptr ? v : "";
            }
            case 'v': {
                read_or_throw(sd_bus_message_enter_container(message, 'v', contents));
                nlohmann::json value = read_value(message, depth + 1);
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            case 'a': {
                if (std::string_view(contents) == "y") {
                    const void* bytes = nullptr;
                    std::size_t size = 0;
                    read_or_throw(sd_bus_message_read_array(message, 'y', &bytes, &size));
                    return {{"bytes", size}};
                }
                const bool is_dict = contents[0] == '{';
                read_or_throw(sd_bus_message_enter_container(message, 'a', contents));
                nlohmann::json value = is_dict ? nlohmann::json::object() : nlohmann::json::array();
                if (is_dict) {
                    // Entry contents: the array's element type without its braces, e.g. "sv".
                    const std::string entry(contents + 1, std::strlen(contents) - 2);
                    while (sd_bus_message_enter_container(message, 'e', entry.c_str()) > 0) {
                        const nlohmann::json key = read_value(message, depth + 1);
                        value[key.is_string() ? key.get<std::string>() : key.dump()] = read_value(message, depth + 1);
                        read_or_throw(sd_bus_message_exit_container(message));
                    }
                } else {
                    while (sd_bus_message_at_end(message, 0) == 0) {
                        value.push_back(read_value(message, depth + 1));
                    }
                }
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            case 'r': {
                read_or_throw(sd_bus_message_enter_container(message, 'r', contents));
                nlohmann::json value = nlohmann::json::array();
                while (sd_bus_message_at_end(message, 0) == 0) {
                    value.push_back(read_value(message, depth + 1));
                }
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            default:
                throw MalformedValue{};
        }
    }

    // Reads Notify's hints (a{sv}) as a JSON object. Hints only add detail, so a hint that cannot
    // be read ends the reading but keeps those before it; the notification is stored either way.
    // Returns false if the rest of the message (expire_timeout) can no longer be read.
    bool read_hints(sd_bus_message* message, nlohmann::json& hints) {
        hints = nlohmann::json::object();
        if (sd_bus_message_enter_container(message, 'a', "{sv}") <= 0) {
            return false;
        }
        try {
            while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
                const char* key = nullptr;
                read_or_throw(sd_bus_message_read(message, "s", &key));
                hints[key] = read_value(message, 0);
                read_or_throw(sd_bus_message_exit_container(message));
            }
            return sd_bus_message_exit_container(message) >= 0;
        } catch (const MalformedValue&) {
            return false;
        }
    }

    // The session bus's id: random, new each time a bus starts (so at every login).
    std::string bus_id(sd_bus* bus) {
        sd_bus_message* raw_reply = nullptr;
        sd_bus_error error = SD_BUS_ERROR_NULL;
        const int r = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                         "GetId", &error, &raw_reply, "");
        sd_bus_error_free(&error);
        check(r, "GetId");
        MessagePtr reply(raw_reply);
        const char* id = nullptr;
        check(sd_bus_message_read(reply.get(), "s", &id), "reading GetId's reply");
        return id;
    }

    // A string member of an object, or "".
    std::string string_member(const nlohmann::json& object, const char* key) {
        const auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    // The icon theme name in a portal notification: "icon" is ["themed", [name, fallback, ...]]. Icons
    // sent as pixels or files are not kept (""): the app's own icon is shown instead.
    std::string portal_icon(const nlohmann::json& content) {
        const auto icon = content.find("icon");
        if (icon == content.end() || !icon->is_array() || icon->size() != 2 || (*icon)[0] != "themed" ||
            !(*icon)[1].is_array() || (*icon)[1].empty() || !(*icon)[1][0].is_string()) {
            return "";
        }
        return (*icon)[1][0].get<std::string>();
    }

    std::string_view close_reason(std::uint32_t reason) {
        switch (reason) {
            case 1:
                return "expired";
            case 2:
                return "dismissed by the user";
            case 3:
                return "closed by CloseNotification";
            default:
                return "undefined";
        }
    }

    // Serials are only unique per connection, so a call is identified by (caller unique name, serial).
    using CallKey = std::pair<std::string, std::uint64_t>;

    class MonitorLoop {
    public:
        MonitorLoop(sd_bus* bus, int wake_fd, std::string bus_id, const nc::MonitorConfig& config,
                    nc::NotificationRepository& repository)
            : bus_(bus), wake_fd_(wake_fd), bus_id_(std::move(bus_id)), config_(config), repository_(repository) {}

        void run() {
            for (;;) {
                sd_bus_message* raw = nullptr;
                const int r = sd_bus_process(bus_, &raw);
                MessagePtr message(raw);
                if (r < 0) {
                    LOG(ERROR) << "Session bus error: " << std::strerror(-r);
                    return;
                }
                if (message) {
                    if (sd_bus_message_is_signal(message.get(), "org.freedesktop.DBus.Local", "Disconnected") > 0) {
                        LOG(ERROR) << "Disconnected from the session bus";
                        return;
                    }
                    handle(message.get());
                    continue;
                }
                if (r > 0) {
                    continue;  // More work queued.
                }
                if (!wait()) {
                    return;  // close() was called.
                }
            }
        }

    private:
        // Whether to record this source on the desktop in use. Asked when a notification arrives, not
        // at the start: at login the daemon runs before the desktop does.
        bool records(nc::NotificationSource source) {
            if (!desktop_) {
                desktop_ = nc::current_desktop();
                if (desktop_) {
                    LOG(INFO) << "Desktop: " << *desktop_;
                }
            }
            const std::vector<nc::NotificationSource>& sources = config_.sources_for(desktop_.value_or(""));
            return std::find(sources.begin(), sources.end(), source) != sources.end();
        }

        // Waits for bus traffic or a stop request. Returns false when asked to stop.
        bool wait() {
            pollfd fds[2] = {
                {sd_bus_get_fd(bus_), static_cast<short>(sd_bus_get_events(bus_)), 0},
                {wake_fd_, POLLIN, 0},
            };

            int timeout_ms = -1;
            std::uint64_t deadline_usec = 0;
            if (sd_bus_get_timeout(bus_, &deadline_usec) > 0 && deadline_usec != UINT64_MAX) {
                timespec ts{};
                clock_gettime(CLOCK_MONOTONIC, &ts);
                const std::uint64_t now_usec = static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000 + ts.tv_nsec / 1000;
                timeout_ms = deadline_usec > now_usec ? static_cast<int>((deadline_usec - now_usec + 999) / 1000) : 0;
            }

            if (poll(fds, 2, timeout_ms) < 0 && errno != EINTR) {
                PLOG(ERROR) << "poll failed";
                return false;
            }
            return (fds[1].revents & POLLIN) == 0;
        }

        void handle(sd_bus_message* message) {
            std::uint8_t type = 0;
            if (sd_bus_message_get_type(message, &type) < 0) {
                return;
            }
            if (type == SD_BUS_MESSAGE_METHOD_CALL) {
                if (sd_bus_message_is_method_call(message, kPortalInterface, "AddNotification") > 0) {
                    on_portal_notification(message);
                } else {
                    on_notify_call(message);
                }
            } else if (type == SD_BUS_MESSAGE_SIGNAL) {
                on_notification_closed(message);
            } else if (type == SD_BUS_MESSAGE_METHOD_RETURN || type == SD_BUS_MESSAGE_METHOD_ERROR) {
                on_reply(message, type == SD_BUS_MESSAGE_METHOD_RETURN);
            }
        }

        // Notify(s app_name, u replaces_id, s app_icon, s summary, s body, as actions, a{sv} hints, i expire_timeout)
        // -> u id
        void on_notify_call(sd_bus_message* message) {
            if (sd_bus_message_is_method_call(message, kNotificationsInterface, "Notify") <= 0 ||
                !records(nc::NotificationSource::kNotify)) {
                return;
            }
            const char* sender = sd_bus_message_get_sender(message);
            std::uint64_t cookie = 0;
            if (sender == nullptr || sd_bus_message_get_cookie(message, &cookie) < 0) {
                return;
            }

            const char* app_name = nullptr;
            std::uint32_t replaces_id = 0;
            const char* app_icon = nullptr;
            const char* summary = nullptr;
            const char* body = nullptr;
            char** actions = nullptr;
            if (sd_bus_message_read(message, "susss", &app_name, &replaces_id, &app_icon, &summary, &body) < 0 ||
                sd_bus_message_read_strv(message, &actions) < 0) {
                LOG(WARNING) << "Ignoring malformed Notify call from " << sender << " (serial " << cookie << ")";
                return;
            }

            nc::Notification notification;
            notification.bus_id = bus_id_;
            notification.sender_id = sender;
            notification.serial = cookie;
            notification.app_name = app_name;
            notification.replaces_id = replaces_id;
            notification.app_icon = app_icon;
            notification.summary = summary;
            notification.body = body;
            for (char** action = actions; action != nullptr && *action != nullptr; ++action) {
                notification.actions.emplace_back(*action);
                std::free(*action);
            }
            std::free(actions);
            nlohmann::json hints;
            std::int32_t expire_timeout = -1;
            if (read_hints(message, hints)) {
                sd_bus_message_read(message, "i", &expire_timeout);  // Stays -1 if absent.
            }
            notification.hints = hints.dump();
            notification.expire_timeout = expire_timeout;
            notification.created_at = now_epoch_seconds();

            // The notification server has not picked an id yet: its reply will carry it, matched to
            // this call by (sender, serial).
            LOG(INFO) << "Notify call: sender " << sender << ", serial " << cookie << ", replaces_id " << replaces_id
                      << ", app \"" << notification.app_name << "\", summary \"" << notification.summary << "\"";

            if (pending_.size() >= kMaxPendingCalls) {
                LOG(WARNING) << "Too many unanswered Notify calls; dropping " << pending_.size() << " of them";
                pending_.clear();
            }
            pending_[{sender, cookie}] = std::move(notification);
        }

        // AddNotification(s app_id, s id, a{sv} notification)
        //
        // Stored right away: the reply is empty. The app's id is kept only as a hint: apps number them
        // from 1 each time they start, so the repository tells notifications apart by their content.
        void on_portal_notification(sd_bus_message* message) {
            if (!records(nc::NotificationSource::kPortal)) {
                return;
            }
            const char* sender = sd_bus_message_get_sender(message);
            std::uint64_t cookie = 0;
            if (sender == nullptr || sd_bus_message_get_cookie(message, &cookie) < 0) {
                return;
            }
            const char* app_id = nullptr;
            const char* portal_id = nullptr;
            nlohmann::json content;
            if (sd_bus_message_read(message, "ss", &app_id, &portal_id) < 0) {
                LOG(WARNING) << "Ignoring malformed AddNotification call from " << sender << " (serial " << cookie
                             << ")";
                return;
            }
            read_hints(message, content);  // The same type as Notify's hints. What can be read is kept.

            nc::Notification notification;
            notification.bus_id = bus_id_;
            notification.sender_id = sender;
            notification.serial = cookie;
            notification.app_name = nc::app_name_for_id(app_id);
            notification.app_icon = portal_icon(content);
            notification.summary = string_member(content, "title");
            notification.body = string_member(content, content.contains("body") ? "body" : "markup-body");
            if (notification.summary.empty() && notification.body.empty()) {
                LOG(WARNING) << "Ignoring AddNotification call from " << sender << " (serial " << cookie
                             << "): no title or body";
                return;
            }
            // The title and body have their own columns.
            content.erase("title");
            content.erase("body");
            notification.hints =
                nlohmann::json{{"desktop-entry", app_id}, {"x-portal-id", portal_id}, {"x-portal", content}}.dump(
                    -1, ' ', false, nlohmann::json::error_handler_t::replace);
            notification.created_at = now_epoch_seconds();

            try {
                const nc::RecordResult recorded = repository_.record_portal_notification(notification);
                LOG(INFO) << "Portal notification: sender " << sender << ", serial " << cookie << ", app \""
                          << notification.app_name << "\" (" << app_id << "), summary \"" << notification.summary
                          << "\", " << (recorded.replaced ? "replaced notification id " : "stored as notification id ")
                          << recorded.id;
            } catch (const std::exception& e) {
                LOG(ERROR) << "Failed to store the portal notification with serial " << cookie << ": " << e.what();
            }
        }

        void on_reply(sd_bus_message* message, bool success) {
            const char* destination = sd_bus_message_get_destination(message);
            std::uint64_t reply_cookie = 0;
            if (destination == nullptr || sd_bus_message_get_reply_cookie(message, &reply_cookie) < 0) {
                return;
            }
            auto it = pending_.find({destination, reply_cookie});
            if (it == pending_.end()) {
                return;  // A reply to some other call made to the notification server.
            }
            nc::Notification notification = std::move(it->second);
            pending_.erase(it);

            if (!success) {
                LOG(WARNING) << "Notify call (serial " << reply_cookie
                             << ") was rejected by the notification server; not stored";
                return;
            }
            std::uint32_t id = 0;
            if (sd_bus_message_read(message, "u", &id) < 0) {
                LOG(WARNING) << "Notify reply (to serial " << reply_cookie << ") carries no id; not stored";
                return;
            }
            notification.dbus_id = id;
            const char* server = sd_bus_message_get_sender(message);  // The notification server's unique name.
            notification.server_name = server != nullptr ? server : "";

            try {
                const nc::RecordResult recorded = repository_.record_notification(notification);
                LOG(INFO) << "Notify reply: serial " << reply_cookie << " -> dbus_id " << id << " from "
                          << notification.server_name << ", "
                          << (recorded.replaced ? "replaced notification id " : "stored as notification id ")
                          << recorded.id;
            } catch (const std::exception& e) {
                LOG(ERROR) << "Failed to store notification with dbus_id " << id << ": " << e.what();
            }
        }

        // NotificationClosed(u id, u reason): id is the dbus_id from the Notify reply.
        void on_notification_closed(sd_bus_message* message) {
            if (sd_bus_message_is_signal(message, kNotificationsInterface, "NotificationClosed") <= 0) {
                return;
            }
            std::uint32_t id = 0;
            std::uint32_t reason = 0;
            if (sd_bus_message_read(message, "uu", &id, &reason) < 0) {
                LOG(WARNING) << "Ignoring malformed NotificationClosed signal";
                return;
            }
            const char* server = sd_bus_message_get_sender(message);
            if (server == nullptr) {
                return;
            }
            const nc::NotificationStatus status = nc::status_for_close_reason(reason);
            try {
                // (bus, server, dbus_id) names exactly one notification.
                const auto closed = repository_.record_close(bus_id_, server, id, status);
                if (closed) {
                    LOG(INFO) << "NotificationClosed: dbus_id " << id << " from " << server << ", reason " << reason
                              << " (" << close_reason(reason) << ") -> notification id " << *closed << " is now "
                              << nc::to_string(status);
                } else {
                    LOG(INFO) << "NotificationClosed: dbus_id " << id << " from " << server << ", reason " << reason
                              << " (" << close_reason(reason)
                              << ") -> no open notification matches (not seen, or already closed)";
                }
            } catch (const std::exception& e) {
                LOG(ERROR) << "Failed to record the close of dbus_id " << id << ": " << e.what();
            }
        }

        sd_bus* bus_;
        int wake_fd_;
        std::string bus_id_;
        const nc::MonitorConfig& config_;
        std::optional<std::string> desktop_;  // Once known; it does not change within a login.
        nc::NotificationRepository& repository_;
        std::map<CallKey, nc::Notification> pending_;
    };

}  // namespace

nc::NotificationListener::NotificationListener(nc::SqliteWrapper& db, const nc::MonitorConfig& config)
    : repository(db), config(config) {}

nc::NotificationListener::~NotificationListener() {
    close();
}

void nc::NotificationListener::open() {
    if (worker.joinable()) {
        throw std::logic_error("NotificationListener is already open");
    }

    sd_bus* raw = nullptr;
    check(sd_bus_new(&raw), "sd_bus_new");
    BusPtr new_bus(raw);
    // Monitor mode must be chosen before connecting: it lets sd-bus hand us messages addressed to others.
    check(sd_bus_set_monitor(new_bus.get(), 1), "sd_bus_set_monitor");
    check(sd_bus_set_address(new_bus.get(), session_bus_address().c_str()), "sd_bus_set_address");
    check(sd_bus_set_bus_client(new_bus.get(), 1), "sd_bus_set_bus_client");
    check(sd_bus_start(new_bus.get()), "connecting to the session bus");
    std::string id = bus_id(new_bus.get());  // Before becoming a monitor: a monitor cannot send.
    become_monitor(new_bus.get(), config);
    LOG(INFO) << "Watching notifications on session bus " << id;

    const int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0) {
        throw std::runtime_error(std::string("eventfd failed: ") + std::strerror(errno));
    }

    bus = new_bus.release();
    wake_fd = fd;
    worker = std::thread([this, id = std::move(id)] { MonitorLoop(bus, wake_fd, id, config, repository).run(); });
}

void nc::NotificationListener::close() {
    if (worker.joinable()) {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto written = ::write(wake_fd, &one, sizeof(one));
        worker.join();
    }
    if (bus != nullptr) {
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
    }
    if (wake_fd >= 0) {
        ::close(wake_fd);
        wake_fd = -1;
    }
}

// NotificationCloser lives here to share the bus helpers above.

nc::NotificationCloser::NotificationCloser() {}

nc::NotificationCloser::~NotificationCloser() {
    close();
}

void nc::NotificationCloser::open() {
    const std::lock_guard<std::mutex> lock(mutex);
    if (bus != nullptr) {
        throw std::logic_error("NotificationCloser is already open");
    }
    sd_bus* raw = nullptr;
    check(sd_bus_new(&raw), "sd_bus_new");
    BusPtr new_bus(raw);
    check(sd_bus_set_address(new_bus.get(), session_bus_address().c_str()), "sd_bus_set_address");
    check(sd_bus_set_bus_client(new_bus.get(), 1), "sd_bus_set_bus_client");
    check(sd_bus_start(new_bus.get()), "connecting to the session bus");
    current_bus_id = bus_id(new_bus.get());
    bus = new_bus.release();
}

void nc::NotificationCloser::close() {
    const std::lock_guard<std::mutex> lock(mutex);
    if (bus != nullptr) {
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
    }
}

std::size_t nc::NotificationCloser::close_popups(const std::vector<nc::ShownNotification>& shown) {
    const std::lock_guard<std::mutex> lock(mutex);
    if (bus == nullptr) {
        return 0;
    }
    // Nothing is waited for, so anything the bus sent us (e.g. NameAcquired) is never read: drop it,
    // so it cannot pile up.
    while (sd_bus_process(bus, nullptr) > 0) {
    }

    std::size_t sent = 0;
    for (const nc::ShownNotification& popup : shown) {
        if (popup.bus_id != current_bus_id || popup.server_name.empty() || popup.server_name[0] != ':') {
            continue;  // Another login's (or no) server: dbus_id could name someone else's popup.
        }
        sd_bus_message* raw = nullptr;
        int r = sd_bus_message_new_method_call(bus, &raw, popup.server_name.c_str(), "/org/freedesktop/Notifications",
                                               kNotificationsInterface, "CloseNotification");
        MessagePtr call(raw);
        if (r >= 0) {
            r = sd_bus_message_append(call.get(), "u", popup.dbus_id);
        }
        if (r >= 0) {
            // Fire and forget: a server that is gone or slow must not hold up the API.
            r = sd_bus_message_set_expect_reply(call.get(), 0);
        }
        if (r >= 0) {
            r = sd_bus_send(bus, call.get(), nullptr);
        }
        if (r < 0) {
            LOG(ERROR) << "CloseNotification for dbus_id " << popup.dbus_id << " on " << popup.server_name
                       << " failed: " << std::strerror(-r);
            continue;
        }
        LOG(INFO) << "CloseNotification: dbus_id " << popup.dbus_id << " on " << popup.server_name;
        ++sent;
    }
    const int flushed = sd_bus_flush(bus);
    if (flushed < 0) {
        LOG(ERROR) << "Sending CloseNotification calls failed: " << std::strerror(-flushed);
    }
    return sent;
}
