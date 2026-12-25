#include "dbus_test_util.hpp"

#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <vector>

bool nc_test::wait_until(const std::function<bool()>& condition, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return condition();
}

bool nc_test::dbus_daemon_available() {
    return std::system("command -v dbus-daemon > /dev/null") == 0;
}

sd_bus* nc_test::connect(const std::string& address) {
    sd_bus* bus = nullptr;
    if (sd_bus_new(&bus) < 0 || sd_bus_set_address(bus, address.c_str()) < 0 || sd_bus_set_bus_client(bus, 1) < 0 ||
        sd_bus_start(bus) < 0) {
        sd_bus_unref(bus);
        throw std::runtime_error("cannot connect to " + address);
    }
    return bus;
}

nc_test::PrivateBus::PrivateBus() {
    char dir_template[] = "/tmp/nc-dbus-XXXXXX";  // Short: unix socket paths are limited to 108 bytes.
    if (mkdtemp(dir_template) == nullptr) {
        throw std::runtime_error("mkdtemp failed");
    }
    dir_ = dir_template;
    const std::string socket = dir_ + "/bus";
    address_ = "unix:path=" + socket;

    std::string address_arg = "--address=" + address_;
    std::vector<char*> argv = {const_cast<char*>("dbus-daemon"),
                               const_cast<char*>("--session"),
                               const_cast<char*>("--nofork"),
                               const_cast<char*>("--nopidfile"),
                               address_arg.data(),
                               nullptr};
    if (posix_spawnp(&pid_, "dbus-daemon", nullptr, nullptr, argv.data(), environ) != 0) {
        pid_ = -1;
        throw std::runtime_error("cannot start dbus-daemon");
    }
    const bool up = nc_test::wait_until(
        [&] {
            struct stat st{};
            return ::stat(socket.c_str(), &st) == 0;
        },
        std::chrono::seconds(5));
    if (!up) {
        throw std::runtime_error("dbus-daemon did not create " + socket);
    }
}

nc_test::PrivateBus::~PrivateBus() {
    if (pid_ > 0) {
        kill(pid_, SIGTERM);
        waitpid(pid_, nullptr, 0);
    }
    std::error_code ignored;
    std::filesystem::remove_all(dir_, ignored);
}

const std::string& nc_test::PrivateBus::address() const {
    return address_;
}

nc_test::FakeNotificationServer::FakeNotificationServer(const std::string& address) {
    std::promise<void> ready;
    auto started = ready.get_future();
    thread_ = std::thread([this, address, ready = std::move(ready)]() mutable {
        try {
            run(address, ready);
        } catch (...) {
            ready.set_exception(std::current_exception());
        }
    });
    try {
        started.get();  // Rethrows if the server failed to start.
    } catch (...) {
        thread_.join();
        throw;
    }
}

nc_test::FakeNotificationServer::~FakeNotificationServer() {
    stop_ = true;
    thread_.join();
}

void nc_test::FakeNotificationServer::run(const std::string& address, std::promise<void>& ready) {
    sd_bus* bus = nc_test::connect(address);
    sd_bus_slot* slot = nullptr;
    int r = sd_bus_add_object(bus, &slot, "/org/freedesktop/Notifications", &FakeNotificationServer::on_message, this);
    if (r >= 0) {
        r = sd_bus_request_name(bus, "org.freedesktop.Notifications", 0);
    }
    if (r < 0) {
        sd_bus_slot_unref(slot);
        sd_bus_flush_close_unref(bus);
        throw std::runtime_error(std::string("fake server setup failed: ") + std::strerror(-r));
    }
    ready.set_value();

    while (!stop_) {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> closes;
        {
            const std::lock_guard<std::mutex> lock(closes_mutex_);
            closes.swap(closes_);
        }
        for (const auto& [id, reason] : closes) {
            sd_bus_emit_signal(bus, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                               "NotificationClosed", "uu", id, reason);
        }
        const int processed = sd_bus_process(bus, nullptr);
        if (processed < 0) {
            break;
        }
        if (processed == 0) {
            sd_bus_wait(bus, 20'000);  // 20 ms, so stop_ is noticed promptly.
        }
    }
    sd_bus_slot_unref(slot);
    sd_bus_flush_close_unref(bus);
}

int nc_test::FakeNotificationServer::on_message(sd_bus_message* message, void* userdata, sd_bus_error* error) {
    auto* self = static_cast<FakeNotificationServer*>(userdata);
    if (sd_bus_message_is_method_call(message, "org.freedesktop.Notifications", "CloseNotification") > 0) {
        std::uint32_t id = 0;
        if (sd_bus_message_read(message, "u", &id) < 0) {
            return -EINVAL;
        }
        {
            const std::lock_guard<std::mutex> lock(self->closes_mutex_);
            self->close_calls_.push_back(id);
            self->closes_.emplace_back(id, 3);  // Emitted before the next message is handled.
        }
        return sd_bus_reply_method_return(message, "");
    }
    if (sd_bus_message_is_method_call(message, "org.freedesktop.Notifications", "Notify") <= 0) {
        return 0;
    }
    const char *app_name, *app_icon, *summary, *body;
    std::uint32_t replaces_id;
    if (sd_bus_message_read(message, "susss", &app_name, &replaces_id, &app_icon, &summary, &body) < 0) {
        return -EINVAL;
    }
    if (std::strcmp(summary, "reject") == 0) {
        return sd_bus_error_set(error, "org.example.Rejected", "rejected by the fake server");
    }
    return sd_bus_reply_method_return(message, "u", replaces_id != 0 ? replaces_id : self->next_id_++);
}

void nc_test::FakeNotificationServer::close_notification(std::uint32_t id, std::uint32_t reason) {
    const std::lock_guard<std::mutex> lock(closes_mutex_);
    closes_.emplace_back(id, reason);
}

std::vector<std::uint32_t> nc_test::FakeNotificationServer::close_calls() {
    const std::lock_guard<std::mutex> lock(closes_mutex_);
    return close_calls_;
}

std::uint32_t nc_test::send_notification(sd_bus* client, const char* app_name, const char* summary, const char* body) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message* reply = nullptr;
    const int r = sd_bus_call_method(client, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                     "org.freedesktop.Notifications", "Notify", &error, &reply, "susssasa{sv}i",
                                     app_name, 0u, "", summary, body, 0, 0, -1);
    sd_bus_error_free(&error);
    if (r < 0) {
        return 0;
    }
    std::uint32_t id = 0;
    sd_bus_message_read(reply, "u", &id);
    sd_bus_message_unref(reply);
    return id;
}

std::uint32_t nc_test::send_notification_with_icon(sd_bus* client, const char* app_name, const char* summary,
                                                   const char* app_icon, const char* desktop_entry,
                                                   bool desktop_entry_is_string, const char* image_path) {
    sd_bus_message* call = nullptr;
    if (sd_bus_message_new_method_call(client, &call, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify") < 0) {
        return 0;
    }
    bool built = sd_bus_message_append(call, "susssas", app_name, 0u, app_icon, summary, "", 0) >= 0 &&
                 sd_bus_message_open_container(call, 'a', "{sv}") >= 0 &&
                 sd_bus_message_append(call, "{sv}", "urgency", "y", static_cast<std::uint8_t>(1)) >= 0;
    if (built && desktop_entry != nullptr) {
        built = desktop_entry_is_string
                    ? sd_bus_message_append(call, "{sv}", "desktop-entry", "s", desktop_entry) >= 0
                    : sd_bus_message_append(call, "{sv}", "desktop-entry", "i", static_cast<std::int32_t>(7)) >= 0;
    }
    if (built && image_path != nullptr) {
        built = sd_bus_message_append(call, "{sv}", "image-path", "s", image_path) >= 0;
    }
    built = built && sd_bus_message_close_container(call) >= 0 && sd_bus_message_append(call, "i", -1) >= 0;

    std::uint32_t id = 0;
    if (built) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        if (sd_bus_call(client, call, 0, &error, &reply) >= 0) {
            sd_bus_message_read(reply, "u", &id);
            sd_bus_message_unref(reply);
        }
        sd_bus_error_free(&error);
    }
    sd_bus_message_unref(call);
    return id;
}

std::uint32_t nc_test::send_replacement(sd_bus* client, std::uint32_t replaces_id, const char* app_name,
                                        const char* summary) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message* reply = nullptr;
    const int r = sd_bus_call_method(client, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                     "org.freedesktop.Notifications", "Notify", &error, &reply, "susssasa{sv}i",
                                     app_name, replaces_id, "", summary, "", 0, 0, -1);
    sd_bus_error_free(&error);
    if (r < 0) {
        return 0;
    }
    std::uint32_t id = 0;
    sd_bus_message_read(reply, "u", &id);
    sd_bus_message_unref(reply);
    return id;
}

std::uint32_t nc_test::send_rich_notification(sd_bus* client) {
    sd_bus_message* call = nullptr;
    if (sd_bus_message_new_method_call(client, &call, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify") < 0) {
        return 0;
    }
    const std::uint8_t pixels[12] = {};
    bool built = sd_bus_message_append(call, "susss", "rich", 0u, "mail-unread", "rich summary", "rich body") >= 0 &&
                 sd_bus_message_append(call, "as", 2, "default", "Open") >= 0 &&
                 sd_bus_message_open_container(call, 'a', "{sv}") >= 0 &&
                 sd_bus_message_append(call, "{sv}", "urgency", "y", static_cast<std::uint8_t>(2)) >= 0 &&
                 sd_bus_message_append(call, "{sv}", "category", "s", "email.arrived") >= 0 &&
                 sd_bus_message_append(call, "{sv}", "x", "i", static_cast<std::int32_t>(-5)) >= 0 &&
                 sd_bus_message_append(call, "{sv}", "resident", "b", 1) >= 0;
    // image-data: (width, height, rowstride, has_alpha, bits_per_sample, channels, data).
    built = built && sd_bus_message_open_container(call, 'e', "sv") >= 0 &&
            sd_bus_message_append(call, "s", "image-data") >= 0 &&
            sd_bus_message_open_container(call, 'v', "(iiibiiay)") >= 0 &&
            sd_bus_message_open_container(call, 'r', "iiibiiay") >= 0 &&
            sd_bus_message_append(call, "iiibii", 2, 2, 6, 0, 8, 3) >= 0 &&
            sd_bus_message_append_array(call, 'y', pixels, sizeof(pixels)) >= 0 &&
            sd_bus_message_close_container(call) >= 0 && sd_bus_message_close_container(call) >= 0 &&
            sd_bus_message_close_container(call) >= 0;
    built = built && sd_bus_message_append(call, "{sv}", "x-nested", "a{sv}", 1, "tags", "as", 2, "a", "b") >= 0;
    built = built && sd_bus_message_close_container(call) >= 0 && sd_bus_message_append(call, "i", 5000) >= 0;

    std::uint32_t id = 0;
    if (built) {
        sd_bus_error error = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        if (sd_bus_call(client, call, 0, &error, &reply) >= 0) {
            sd_bus_message_read(reply, "u", &id);
            sd_bus_message_unref(reply);
        }
        sd_bus_error_free(&error);
    }
    sd_bus_message_unref(call);
    return id;
}

bool nc_test::send_portal_notification(sd_bus* client, const char* app_id, const char* id, const char* title,
                                       const char* body) {
    sd_bus_message* call = nullptr;
    // Addressed to a connection that exists (the fake notification server): the bus shows monitors
    // the call whether or not anything handles it.
    if (sd_bus_message_new_method_call(client, &call, "org.freedesktop.Notifications",
                                       "/org/freedesktop/portal/desktop", "org.freedesktop.impl.portal.Notification",
                                       "AddNotification") < 0) {
        return false;
    }
    const bool sent = sd_bus_message_append(call, "ssa{sv}", app_id, id, 4, "title", "s", title, "body", "s", body,
                                            "priority", "s", "normal", "icon", "(sv)", "themed", "as", 2,
                                            "dialog-information", "dialog-information-symbolic") >= 0 &&
                      sd_bus_message_set_expect_reply(call, 0) >= 0 && sd_bus_send(client, call, nullptr) >= 0 &&
                      sd_bus_flush(client) >= 0;
    sd_bus_message_unref(call);
    return sent;
}
