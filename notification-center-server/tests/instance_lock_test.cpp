#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "notification_center/instance_lock.hpp"

namespace {

    class TempDir {
    public:
        TempDir() {
            char dir_template[] = "/tmp/nc-lock-XXXXXX";
            if (mkdtemp(dir_template) == nullptr) {
                throw std::runtime_error("mkdtemp failed");
            }
            path_ = dir_template;
        }
        ~TempDir() {
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
        std::string file(const std::string& name) const { return path_ + "/" + name; }

    private:
        std::string path_;
    };

    // Runs body in a child process and returns its exit code. The child never returns into Catch2.
    template <typename F>
    int in_child_process(F body) {
        const pid_t pid = fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            int code = 0;
            try {
                code = body();
            } catch (...) {
                code = 100;
            }
            _exit(code);  // Skip atexit handlers and destructors inherited from the parent.
        }
        int status = 0;
        REQUIRE(waitpid(pid, &status, 0) == pid);
        REQUIRE(WIFEXITED(status));
        return WEXITSTATUS(status);
    }

    // Exit codes for the child bodies below.
    constexpr int kLocked = 0;
    constexpr int kRefused = 1;

    int try_lock(const std::string& path) {
        try {
            nc::InstanceLock lock(path);
            return kLocked;
        } catch (const std::runtime_error&) {
            return kRefused;
        }
    }

}  // namespace

TEST_CASE("A second lock on the same file is refused, naming the holder") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    nc::InstanceLock first(path);

    CHECK(first.lock_path() == path);
    CHECK_THROWS_WITH(nc::InstanceLock(path),
                      Catch::Matchers::ContainsSubstring("already running") &&
                          Catch::Matchers::ContainsSubstring("pid " + std::to_string(getpid())));
}

TEST_CASE("Another process cannot take the lock while it is held") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    nc::InstanceLock held(path);

    CHECK(in_child_process([&] { return try_lock(path); }) == kRefused);
}

TEST_CASE("The lock is free again once its holder is destroyed") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    {
        nc::InstanceLock first(path);
    }

    nc::InstanceLock second(path);
    CHECK(in_child_process([&] { return try_lock(path); }) == kRefused);
}

TEST_CASE("A crashed holder does not leave the lock stuck") {
    TempDir dir;
    const auto path = dir.file("db.lock");

    // The child takes the lock and exits without running any destructor, like a crash or kill -9.
    CHECK(in_child_process([&] {
              new nc::InstanceLock(path);  // Leaked on purpose: never released by our code.
              return kLocked;
          }) == kLocked);

    CHECK(std::filesystem::exists(path));  // The file stays behind...
    nc::InstanceLock after_crash(path);    // ...but the kernel released the lock.
}

TEST_CASE("The lock file is private and records the holder's pid") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    nc::InstanceLock lock(path);

    struct stat st{};
    REQUIRE(::stat(path.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);

    std::ifstream in(path);
    std::string content;
    std::getline(in, content);
    CHECK(content == std::to_string(getpid()));
}

TEST_CASE("A stale pid from an earlier run is overwritten") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    std::ofstream(path) << "999999999 and some leftover junk\n";

    nc::InstanceLock lock(path);
    std::ifstream in(path);
    std::string content;
    std::getline(in, content);
    CHECK(content == std::to_string(getpid()));
}

TEST_CASE("stop_holder stops the process holding the lock") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    int ready[2];
    REQUIRE(::pipe(ready) == 0);
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        ::signal(SIGTERM, SIG_DFL);  // Not Catch2's handler.
        new nc::InstanceLock(path);
        [[maybe_unused]] const auto written = ::write(ready[1], "x", 1);
        for (;;) {
            ::pause();
        }
    }
    char byte = 0;
    REQUIRE(::read(ready[0], &byte, 1) == 1);
    ::close(ready[0]);
    ::close(ready[1]);

    nc::InstanceLock::stop_holder(path, std::chrono::seconds(5));

    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGTERM);
    CHECK(in_child_process([&] { return try_lock(path); }) == kLocked);
}

TEST_CASE("stop_holder gives up on a process that does not stop") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    int ready[2];
    REQUIRE(::pipe(ready) == 0);
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        ::signal(SIGTERM, SIG_IGN);
        new nc::InstanceLock(path);
        [[maybe_unused]] const auto written = ::write(ready[1], "x", 1);
        for (;;) {
            ::pause();
        }
    }
    char byte = 0;
    REQUIRE(::read(ready[0], &byte, 1) == 1);
    ::close(ready[0]);
    ::close(ready[1]);

    CHECK_THROWS_WITH(nc::InstanceLock::stop_holder(path, std::chrono::milliseconds(200)),
                      Catch::Matchers::ContainsSubstring("did not stop"));
    ::kill(child, SIGKILL);
    REQUIRE(waitpid(child, nullptr, 0) == child);
}

TEST_CASE("stop_holder leaves a leftover pid alone when the lock is free") {
    TempDir dir;
    const auto path = dir.file("db.lock");
    std::ofstream(path) << getpid() << "\n";  // Signalling it would end this test.

    CHECK_NOTHROW(nc::InstanceLock::stop_holder(path, std::chrono::seconds(1)));
    CHECK_NOTHROW(nc::InstanceLock::stop_holder(dir.file("never-made.lock"), std::chrono::seconds(1)));
}

TEST_CASE("A lock file that cannot be created throws") {
    CHECK_THROWS_WITH(nc::InstanceLock("/nonexistent-dir/db.lock"),
                      Catch::Matchers::ContainsSubstring("cannot open lock file"));
}
