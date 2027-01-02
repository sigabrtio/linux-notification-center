#include "notification_center/instance_lock.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>

#include "notification_center/utils.hpp"

using namespace nc::utils;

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
