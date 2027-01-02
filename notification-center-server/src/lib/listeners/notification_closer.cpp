#include <systemd/sd-bus.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <glog/logging.h>

#include "notification_center/listener.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/utils.hpp"

using namespace nc::utils;
using nc::BusUnref;
using nc::MessageUnref;

nc::NotificationCloser::NotificationCloser() = default;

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
    std::unique_ptr<sd_bus, BusUnref> new_bus(raw);
    check(sd_bus_set_address(new_bus.get(), session_bus_address().c_str()), "sd_bus_set_address");
    check(sd_bus_set_bus_client(new_bus.get(), 1), "sd_bus_set_bus_client");
    check(sd_bus_start(new_bus.get()), "connecting to the session bus");
    current_bus_id = get_bus_id(new_bus.get());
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
                                               nc::kNotificationsInterface, "CloseNotification");
        std::unique_ptr<sd_bus_message, MessageUnref> call(raw);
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
    if (const int flushed = sd_bus_flush(bus); flushed < 0) {
        LOG(ERROR) << "Sending CloseNotification calls failed: " << std::strerror(-flushed);
    }
    return sent;
}
