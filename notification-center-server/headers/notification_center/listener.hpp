#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <systemd/sd-bus.h>

#include "notification.hpp"

namespace nc {
    constexpr auto kNotificationsInterface = "org.freedesktop.Notifications";
    constexpr auto kPortalInterface = "org.freedesktop.impl.portal.Notification";

    // Deleters
    struct BusUnref {
        void operator()(sd_bus* bus) const { sd_bus_flush_close_unref(bus); }
    };

    struct MessageUnref {
        void operator()(sd_bus_message* message) const { sd_bus_message_unref(message); }
    };

    // Hashes a call's (sender, serial).
    struct CallKeyHash {
        std::size_t operator()(const std::pair<std::string, std::uint64_t>& key) const noexcept {
            const std::size_t sender = std::hash<std::string>{}(key.first);
            const std::size_t serial = std::hash<std::uint64_t>{}(key.second);
            return sender ^ (serial + 0x9e3779b97f4a7c15 + (sender << 6) + (sender >> 2));
        }
    };

    class DBusListener {
    protected:
        std::unique_ptr<sd_bus, BusUnref> bus;
        std::string bus_id;  // The session bus's id, new at every login. Set by open().

        std::vector<std::string> rules;

        std::thread worker;
        int wake_fd;

        std::function<void()> bus_lost_handler;  // May be empty.

        void run();
        // Logs why the worker thread can no longer listen, and calls bus_lost_handler.
        void bus_lost(const std::string& reason);
        bool wait();

    public:
        DBusListener();

        virtual ~DBusListener();
        virtual void handle(sd_bus_message* message) = 0;
        // Called, on the worker thread, if the listener stops by itself because the bus connection
        // failed; not when close() stops it. Set before open(). Must not call close().
        void on_bus_lost(const std::function<void()>& handler);
        virtual void open();
        virtual void close();
    };

    class NotifyInterfaceListener : public DBusListener {
    private:
        std::unordered_map<std::pair<std::string, std::uint64_t>, Notification, CallKeyHash> pending;
        NotificationRepository repository;

        void on_notify_call(sd_bus_message* message);
        void on_reply(sd_bus_message* message, bool success);
        void on_notification_closed(sd_bus_message* message);

    public:
        explicit NotifyInterfaceListener(const NotificationRepository& repository);
        ~NotifyInterfaceListener() override;  // Calls close().
        void handle(sd_bus_message* message) override;
    };

    class PortalListener : public DBusListener {
    private:
        NotificationRepository repository;

    public:
        explicit PortalListener(const NotificationRepository& repository);
        ~PortalListener() override;  // Calls close().
        void handle(sd_bus_message* message) override;
    };

    // Closes popups on the desktop (CloseNotification) for notifications dismissed through the API.
    // Has its own session bus connection: the listeners' are monitors, which cannot send.
    //
    // The notification server answers with NotificationClosed (reason 3), which the listener
    // ignores: by then the notification is no longer OPEN.
    class NotificationCloser {
    private:
        std::mutex mutex;  // sd-bus connections are not thread-safe; requests run on several threads.
        sd_bus* bus = nullptr;
        std::string current_bus_id;

    public:
        NotificationCloser();
        ~NotificationCloser();  // Calls close().

        // Un-copyable
        NotificationCloser(const NotificationCloser&) = delete;
        NotificationCloser(NotificationCloser&&) = delete;
        NotificationCloser& operator=(const NotificationCloser&) = delete;

        // Connects to the session bus, as DBusListener::open does. Throws std::runtime_error on
        // failure, std::logic_error if already open.
        void open();
        // Disconnects. Safe to call when not open.
        void close();

        // Asks each popup's notification server, by the unique name that showed it, to close it.
        // Skips popups from another session bus (an earlier login: its ids now mean nothing, or
        // another notification). A notification server that has since gone gets nothing: the bus
        // drops calls to its unique name, which is never reused. Does not wait for answers;
        // failures are logged. Returns how many requests were sent.
        std::size_t close_popups(const std::vector<ShownNotification>& shown);
    };
}