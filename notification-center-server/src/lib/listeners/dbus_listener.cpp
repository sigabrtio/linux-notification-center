#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

#include <glog/logging.h>
#include <sys/eventfd.h>
#include <sys/poll.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include "notification_center/listener.hpp"
#include "notification_center/utils.hpp"

using namespace nc::utils;

using nc::MessageUnref;

nc::DBusListener::DBusListener() : bus{nullptr}, wake_fd{-1} {}

bool nc::DBusListener::wait() {
    pollfd fds[2] = {
        {.fd = sd_bus_get_fd(bus.get()), .events = static_cast<short>(sd_bus_get_events(bus.get())), .revents = 0},
        {.fd = wake_fd, .events = POLLIN, .revents = 0},
    };
    int timeout_ms = -1;
    std::uint64_t deadline_usec = 0;
    if (sd_bus_get_timeout(bus.get(), &deadline_usec) > 0 && deadline_usec != UINT64_MAX) {
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const std::uint64_t now_usec = static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000 + ts.tv_nsec / 1000;
        timeout_ms = deadline_usec > now_usec ? static_cast<int>((deadline_usec - now_usec + 999) / 1000) : 0;
    }

    if (poll(fds, 2, timeout_ms) < 0 && errno != EINTR) {
        bus_lost(std::string("poll failed: ") + std::strerror(errno));
        return false;
    }
    return (fds[1].revents & POLLIN) == 0;
}

void nc::DBusListener::run() {
    for (;;) {
        sd_bus_message* raw = nullptr;
        const int r = sd_bus_process(bus.get(), &raw);
        std::unique_ptr<sd_bus_message, MessageUnref> message(raw);
        if (r < 0) {
            bus_lost(std::string("session bus error: ") + std::strerror(-r));
            return;
        }
        if (message) {
            if (sd_bus_message_is_signal(message.get(), "org.freedesktop.DBus.Local", "Disconnected") > 0) {
                bus_lost("disconnected from the session bus");
                return;
            }
            handle(message.get());
            // wait() only runs once the queue is empty, which constant traffic may never allow.
            std::uint64_t stop = 0;
            if (::read(wake_fd, &stop, sizeof(stop)) > 0) {
                return;  // close() was called.
            }
            continue;
        }
        if (r > 0) {
            continue;  // More work queued.
        }
        if (!wait()) {
            return;  // close() was called, or the bus was lost.
        }
    }
}

void nc::DBusListener::bus_lost(const std::string& reason) {
    LOG(ERROR) << "Stopped listening: " << reason;
    if (bus_lost_handler) {
        bus_lost_handler();
    }
}

void nc::DBusListener::on_bus_lost(const std::function<void()>& handler) {
    bus_lost_handler = handler;
}

void nc::DBusListener::open() {
    if (worker.joinable()) {
        LOG(ERROR) << "DBus listener already open";
        throw std::logic_error("DBusListener is already open");
    }

    bus = new_sd_bus();
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

    if (bus == nullptr) {
        throw std::runtime_error("Failed to instantiate bus");
    }

    // Before becoming a monitor, which cannot send, and before the worker thread uses the connection.
    bus_id = get_bus_id(bus.get());
    register_as_monitor(bus.get(), rules);

    if (wake_fd < 0) {
        LOG(ERROR) << "Failed to initialize wake_fd fd";
        throw std::runtime_error("Failed to create wake-fd");
    }

    worker = std::thread{[this]() -> void { run(); }};
}

void nc::DBusListener::close() {
    if (worker.joinable()) {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto written = ::write(wake_fd, &one, sizeof(one));
        worker.join();
    }
    if (bus != nullptr) {
        bus = nullptr;
    }
    if (wake_fd >= 0) {
        ::close(wake_fd);
        wake_fd = -1;
    }
}

nc::DBusListener::~DBusListener() {
    DBusListener::close();
}
