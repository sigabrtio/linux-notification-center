#pragma once

#include <chrono>
#include <string>

namespace nc {

    // Ensures only one process uses a resource (e.g. the database) at a time, by holding an exclusive
    // flock() on a lock file for as long as the object lives.
    //
    // The kernel releases the lock when the file descriptor closes, which includes the process exiting
    // or crashing, so a leftover lock file never blocks a later start. The file is deliberately not
    // deleted on release: unlinking a lock file lets a third process lock a fresh file of the same
    // name while a second one still holds the old one.
    class InstanceLock {
    private:
        int fd = -1;
        std::string path;

    public:
        // Creates path if needed (mode 0600), locks it without waiting and records this process's pid in it.
        // Throws std::runtime_error if another process holds the lock (naming its pid when known) or if
        // the file cannot be opened.
        explicit InstanceLock(const std::string& path);
        ~InstanceLock();  // Releases the lock.

        // Un-copyable
        InstanceLock(const InstanceLock&) = delete;
        InstanceLock(InstanceLock&&) = delete;
        InstanceLock& operator=(const InstanceLock&) = delete;

        const std::string& lock_path() const;

        // Asks the process holding the lock at path to stop (SIGTERM) and waits until the lock is
        // free. Does nothing if no process holds it. Throws std::runtime_error if the holder cannot be
        // stopped or still holds the lock after timeout.
        static void stop_holder(const std::string& path, std::chrono::milliseconds timeout);
    };

}
