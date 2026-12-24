#include <glog/logging.h>
#include <nlohmann/json.hpp>

#include "notification_center/desktop_file.hpp"
#include "notification_center/listener.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/utils.hpp"

using namespace nc::utils;
using nc::Notification;

nc::PortalListener::PortalListener(const NotificationRepository& repository) : repository{repository} {
    rules = {
        // The call carries everything: the reply is empty, and nothing reports a close.
        "type='method_call',interface='org.freedesktop.impl.portal.Notification',member='AddNotification'",
    };
}

nc::PortalListener::~PortalListener() {
    DBusListener::close();  // Stops the worker thread before repository is destroyed.
}

void nc::PortalListener::handle(sd_bus_message* message) {
    // The bus also sends every connection a few messages of its own, such as NameAcquired.
    if (sd_bus_message_is_method_call(message, kPortalInterface, "AddNotification") <= 0) {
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
        LOG(WARNING) << "Ignoring malformed AddNotification call from " << sender << " (serial " << cookie << ")";
        return;
    }
    read_hints(message, content);  // The same type as Notify's hints. What can be read is kept.

    Notification notification;
    notification.bus_id = bus_id;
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
        const nc::RecordResult recorded = repository.record_portal_notification(notification);
        // Without the summary or body, which may be private (see NotifyInterfaceListener).
        LOG(INFO) << "Portal notification: sender " << sender << ", serial " << cookie << ", app \""
                  << notification.app_name << "\" (" << app_id << "), "
                  << (recorded.replaced ? "replaced notification id " : "stored as notification id ") << recorded.id;
    } catch (const std::exception& e) {
        LOG(ERROR) << "Failed to store the portal notification with serial " << cookie << ": " << e.what();
    }
}