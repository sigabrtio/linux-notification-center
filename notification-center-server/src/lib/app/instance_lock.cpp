#include "notification_center/instance_lock.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "notification_center/utils.hpp"

using namespace nc::utils;

nc::InstanceLock::InstanceLock(const std::string& path) : path(path) {
    fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        throw std::runtime_error("cannot open lock file " + path + ": " + std::strerror(errno));
    }

    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int lock_errno = errno;
        const std::optional<pid_t> pid = recorded_holder(fd);
        const std::string holder = pid ? " (pid " + std::to_string(*pid) + ")" : "";
        ::close(fd);
        fd = -1;
        if (lock_errno == EWOULDBLOCK) {
            throw std::runtime_error("another notification-centerd" + holder + " is already running (holds " + path +
                                     ")");
        }
        throw std::runtime_error("cannot lock " + path + ": " + std::strerror(lock_errno));
    }

    // Record who holds the lock, for the message above. Best effort: the lock itself is what matters.
    const std::string pid = std::to_string(::getpid()) + "\n";
    if (::ftruncate(fd, 0) == 0) {
        [[maybe_unused]] const auto written = ::pwrite(fd, pid.data(), pid.size(), 0);
    }
}

nc::InstanceLock::~InstanceLock() {
    if (fd >= 0) {
        ::close(fd);  // Releases the flock.
    }
}

const std::string& nc::InstanceLock::lock_path() const {
    return path;
}

void nc::InstanceLock::stop_holder(const std::string& path, std::chrono::milliseconds timeout) {
    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            return;  // Never locked.
        }
        throw std::runtime_error("cannot open lock file " + path + ": " + std::strerror(errno));
    }

    // Only a process that holds the lock is ever signalled: if the lock is free, the recorded pid is
    // left over and may by now belong to another program.
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::optional<pid_t> stopped;
    while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int lock_errno = errno;
        const std::optional<pid_t> holder = recorded_holder(fd);
        std::string failure;
        if (lock_errno != EWOULDBLOCK) {
            failure = "cannot lock " + path + ": " + std::strerror(lock_errno);
        } else if (std::chrono::steady_clock::now() >= deadline) {
            failure = "the running notification-centerd did not stop (holds " + path + ")";
        } else if (holder && !stopped) {
            if (::kill(*holder, SIGTERM) != 0 && errno != ESRCH) {
                failure =
                    "cannot stop notification-centerd (pid " + std::to_string(*holder) + "): " + std::strerror(errno);
            }
            stopped = holder;
        }
        if (!failure.empty()) {
            ::close(fd);
            throw std::runtime_error(failure);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::close(fd);  // Releases the lock for the caller to take.
}
