#pragma once

// Test helpers for code that talks to the session bus: a private dbus-daemon, a fake
// notification server, and a client that sends notifications like an application would.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/types.h>

// Included, not forward-declared: systemd before 256 declares sd_bus_error as a typedef of an
// unnamed struct, which a `struct sd_bus_error;` declaration conflicts with.
#include <systemd/sd-bus.h>

namespace nc_test {

    // Polls condition every 10 ms until it holds or timeout passes. Returns its final value.
    bool wait_until(const std::function<bool()>& condition, std::chrono::milliseconds timeout);

    // True if dbus-daemon is on PATH. Tests that need PrivateBus should SKIP otherwise.
    bool dbus_daemon_available();

    // Connects a plain client to a bus address. Throws std::runtime_error on failure.
    sd_bus* connect(const std::string& address);

    // A dbus-daemon on a socket in a fresh temporary directory, killed on destruction.
    class PrivateBus {
    public:
        PrivateBus();
        ~PrivateBus();

        PrivateBus(const PrivateBus&) = delete;
        PrivateBus& operator=(const PrivateBus&) = delete;

        const std::string& address() const;

    private:
        pid_t pid_ = -1;
        std::string dir_;
        std::string address_;
    };

    // Owns org.freedesktop.Notifications and answers Notify with ids 42, 43, ..., or with
    // replaces_id when that is non-zero (as real servers do when updating a notification).
    // A notification whose summary is "reject" gets an error reply instead.
    class FakeNotificationServer {
    public:
        explicit FakeNotificationServer(const std::string& address);
        ~FakeNotificationServer();

        FakeNotificationServer(const FakeNotificationServer&) = delete;
        FakeNotificationServer& operator=(const FakeNotificationServer&) = delete;

        // Emits NotificationClosed(id, reason), as when a popup expires (1), the user dismisses
        // it (2) or the app closes it (3). Sent from the server's thread within ~20 ms.
        void close_notification(std::uint32_t id, std::uint32_t reason);

        // The ids CloseNotification was called with, in order. Like a real server, each call is
        // answered with NotificationClosed(id, 3).
        std::vector<std::uint32_t> close_calls();

    private:
        void run(const std::string& address, std::promise<void>& ready);
        static int on_message(sd_bus_message* message, void* userdata, sd_bus_error* error);

        std::atomic<bool> stop_ = false;
        std::uint32_t next_id_ = 42;
        std::mutex closes_mutex_;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> closes_;  // (id, reason) waiting to be sent.
        std::vector<std::uint32_t> close_calls_;                       // Guarded by closes_mutex_ too.
        std::thread thread_;
    };

    // Sends Notify as an application would. Returns the id from the reply, or 0 on an error reply.
    std::uint32_t send_notification(sd_bus* client, const char* app_name, const char* summary, const char* body);

    // Like send_notification, updating notification replaces_id.
    std::uint32_t send_replacement(sd_bus* client, std::uint32_t replaces_id, const char* app_name,
                                   const char* summary);

    // Makes the call the desktop portal makes on the desktop for an app's notification, with a themed
    // icon ("dialog-information") and a priority. Returns whether it was sent; no reply is awaited
    // (nothing on the test bus answers it).
    bool send_portal_notification(sd_bus* client, const char* app_id, const char* id, const char* title,
                                  const char* body);

    // Sends a notification with actions {"default", "Open"} and a hint of every shape: "urgency"
    // (byte), "category" (string), "x" (int32), "resident" (bool), "image-data" (the spec's
    // (iiibiiay) struct, with 12 pixel bytes) and "x-nested" (a{sv} holding an array of strings),
    // and expire_timeout 5000.
    std::uint32_t send_rich_notification(sd_bus* client);

    // Like send_notification, with an app_icon and hints: an "urgency" byte (as real apps send);
    // unless desktop_entry is null, a "desktop-entry" hint; unless image_path is null, an
    // "image-path" hint. desktop_entry_is_string = false sends the desktop-entry hint as an int32
    // instead, as a misbehaving app might.
    std::uint32_t send_notification_with_icon(sd_bus* client, const char* app_name, const char* summary,
                                              const char* app_icon, const char* desktop_entry,
                                              bool desktop_entry_is_string, const char* image_path);

}
