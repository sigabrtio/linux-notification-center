#include "notification_center/instance_lock.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <stdexcept>
#include <string>

// File-local helpers (internal linkage).
namespace {

    // " (pid 1234)" if the lock file holds a pid, else "". Only used for the error message.
    std::string recorded_holder(int fd) {
        char buffer[32] = {};
        const ssize_t n = ::pread(fd, buffer, sizeof(buffer) - 1, 0);
        if (n <= 0) {
            return "";
        }
        long pid = 0;
        const auto [end, ec] = std::from_chars(buffer, buffer + n, pid);
        if (ec != std::errc() || end == buffer || pid <= 0) {
            return "";
        }
        return " (pid " + std::to_string(pid) + ")";
    }

}  // namespace

nc::InstanceLock::InstanceLock(const std::string& path) : path(path) {
    fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        throw std::runtime_error("cannot open lock file " + path + ": " + std::strerror(errno));
    }

    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int lock_errno = errno;
        const std::string holder = lock_errno == EWOULDBLOCK ? recorded_holder(fd) : "";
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
