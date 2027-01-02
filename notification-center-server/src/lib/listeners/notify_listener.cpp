#include <glog/logging.h>
#include <nlohmann/json.hpp>

#include "notification_center/listener.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/utils.hpp"

using namespace nc::utils;
using nc::Notification;

nc::NotifyInterfaceListener::NotifyInterfaceListener(const NotificationRepository& repository)
    : repository{repository} {
    rules = {
        // New notifications: the call carries the content...
        "type='method_call',interface='org.freedesktop.Notifications',member='Notify'",
        // ...and the server's reply carries the id it assigned.
        "type='method_return',sender='org.freedesktop.Notifications'",
        // Failed calls, so their pending entries can be dropped.
        "type='error',sender='org.freedesktop.Notifications'",
        // A notification went away (timed out, dismissed, closed by the app).
        "type='signal',interface='org.freedesktop.Notifications',member='NotificationClosed'",
    };
}

nc::NotifyInterfaceListener::~NotifyInterfaceListener() {
    DBusListener::close();  // Stops the worker thread before pending and repository are destroyed.
}

void nc::NotifyInterfaceListener::handle(sd_bus_message* message) {
    std::uint8_t type = 0;
    if (sd_bus_message_get_type(message, &type) < 0) {
        return;
    }
    if (type == SD_BUS_MESSAGE_METHOD_CALL) {
        on_notify_call(message);
    } else if (type == SD_BUS_MESSAGE_SIGNAL) {
        on_notification_closed(message);
    } else if (type == SD_BUS_MESSAGE_METHOD_RETURN || type == SD_BUS_MESSAGE_METHOD_ERROR) {
        on_reply(message, type == SD_BUS_MESSAGE_METHOD_RETURN);
    }
}

void nc::NotifyInterfaceListener::on_notify_call(sd_bus_message* message) {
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

    Notification notification;
    notification.bus_id = bus_id;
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
    // Never log the summary or body: they may hold private messages or one-time codes, and the journal
    // keeps them after the user clears the history.
    LOG(INFO) << "Notify call: sender " << sender << ", serial " << cookie << ", replaces_id " << replaces_id
              << ", app \"" << notification.app_name << "\"";

    if (pending.size() >= kMaxPendingCalls) {
        LOG(WARNING) << "Too many unanswered Notify calls; dropping " << pending.size() << " of them";
        pending.clear();
    }
    pending[{sender, cookie}] = std::move(notification);
}

void nc::NotifyInterfaceListener::on_reply(sd_bus_message* message, bool success) {
    const char* destination = sd_bus_message_get_destination(message);
    std::uint64_t reply_cookie = 0;
    if (destination == nullptr || sd_bus_message_get_reply_cookie(message, &reply_cookie) < 0) {
        return;
    }
    auto it = pending.find({destination, reply_cookie});
    if (it == pending.end()) {
        return;  // A reply to some other call made to the notification server.
    }
    nc::Notification notification = std::move(it->second);
    pending.erase(it);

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
        const nc::RecordResult recorded = repository.record_notification(notification);
        LOG(INFO) << "Notify reply: serial " << reply_cookie << " -> dbus_id " << id << " from "
                  << notification.server_name << ", "
                  << (recorded.replaced ? "replaced notification id " : "stored as notification id ") << recorded.id;
    } catch (const std::exception& e) {
        LOG(ERROR) << "Failed to store notification with dbus_id " << id << ": " << e.what();
    }
}

void nc::NotifyInterfaceListener::on_notification_closed(sd_bus_message* message) {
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
        if (const auto closed = repository.record_close(bus_id, server, id, status)) {
            LOG(INFO) << "NotificationClosed: dbus_id " << id << " from " << server << ", reason " << reason << " ("
                      << close_reason(reason) << ") -> notification id " << *closed << " is now "
                      << nc::to_string(status);
        } else {
            LOG(INFO) << "NotificationClosed: dbus_id " << id << " from " << server << ", reason " << reason << " ("
                      << close_reason(reason) << ") -> no open notification matches (not seen, or already closed)";
        }
    } catch (const std::exception& e) {
        LOG(ERROR) << "Failed to record the close of dbus_id " << id << ": " << e.what();
    }
}
