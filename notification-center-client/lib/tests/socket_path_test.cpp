#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>

#include "notification_center_client/socket_path.hpp"

namespace {

    using Catch::Matchers::ContainsSubstring;

    class TempDir {
    public:
        TempDir() {
            char dir_template[] = "/tmp/ncc-path-XXXXXX";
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

    std::string make_dir(const TempDir& tmp, const std::string& name, mode_t mode) {
        const auto dir = tmp.file(name);
        REQUIRE(::mkdir(dir.c_str(), 0700) == 0);
        REQUIRE(::chmod(dir.c_str(), mode) == 0);  // chmod: unaffected by the umask.
        return dir;
    }

}  // namespace

TEST_CASE("XDG_RUNTIME_DIR decides the socket path when set") {
    const auto result = ncc::resolve_socket_path(std::string("/run/user/4242"), "/unused");
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == "/run/user/4242/notification-center.sock");
}

TEST_CASE("Without XDG_RUNTIME_DIR, a private fallback directory is used") {
    TempDir tmp;
    const auto dir = make_dir(tmp, "runtime", 0700);

    for (const auto& unset : {std::optional<std::string>(), std::optional<std::string>("")}) {
        const auto result = ncc::resolve_socket_path(unset, dir);
        REQUIRE(result.is_ok());
        CHECK(result.get_ok() == dir + "/notification-center.sock");
    }
}

TEST_CASE("A fallback directory that is not private to the user is refused") {
    TempDir tmp;

    SECTION("readable by others") {
        const auto result = ncc::resolve_socket_path(std::nullopt, make_dir(tmp, "open", 0755));
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kNoSocketPath);
        CHECK_THAT(result.get_error().message, ContainsSubstring("accessible to other users"));
    }

    SECTION("missing") {
        const auto result = ncc::resolve_socket_path(std::nullopt, tmp.file("missing"));
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kNoSocketPath);
        CHECK_THAT(result.get_error().message, ContainsSubstring("XDG_RUNTIME_DIR is not set"));
    }

    SECTION("a symlink, even to a private directory") {
        const auto target = make_dir(tmp, "private", 0700);
        const auto link = tmp.file("link");
        REQUIRE(::symlink(target.c_str(), link.c_str()) == 0);

        const auto result = ncc::resolve_socket_path(std::nullopt, link);
        REQUIRE_FALSE(result.is_ok());
        CHECK_THAT(result.get_error().message, ContainsSubstring("not a directory"));
    }

    SECTION("a regular file") {
        const auto file = tmp.file("file");
        std::ofstream(file) << "x";
        const auto result = ncc::resolve_socket_path(std::nullopt, file);
        REQUIRE_FALSE(result.is_ok());
        CHECK_THAT(result.get_error().message, ContainsSubstring("not a directory"));
    }
}

TEST_CASE("default_socket_path reads XDG_RUNTIME_DIR from the environment") {
    const char* saved = std::getenv("XDG_RUNTIME_DIR");
    const std::string original = saved != nullptr ? saved : "";

    setenv("XDG_RUNTIME_DIR", "/run/user/4242", 1);
    const auto result = ncc::default_socket_path();
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == "/run/user/4242/notification-center.sock");

    if (saved != nullptr) {
        setenv("XDG_RUNTIME_DIR", original.c_str(), 1);
    } else {
        unsetenv("XDG_RUNTIME_DIR");
    }
}
