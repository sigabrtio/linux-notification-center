#include "notification_center_client/socket_path.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

// File-local helpers (internal linkage).
namespace {

    cgrapht::Result<std::string, ncc::Error> no_socket_path(const std::string& message) {
        return cgrapht::Result<std::string, ncc::Error>::error(ncc::Error{ncc::ErrorKind::kNoSocketPath, 0, message});
    }

    // Empty string if dir is a real directory owned by this user and closed to everyone else;
    // otherwise the reason it is not.
    std::string why_not_private(const std::string& dir) {
        struct stat st {};
        if (::lstat(dir.c_str(), &st) != 0) {  // lstat: a symlink is not good enough.
            return std::strerror(errno);
        }
        if (!S_ISDIR(st.st_mode)) {
            return "not a directory";
        }
        if (st.st_uid != ::getuid()) {
            return "owned by another user";
        }
        if ((st.st_mode & 0077) != 0) {
            return "accessible to other users";
        }
        return "";
    }

}  // namespace

cgrapht::Result<std::string, ncc::Error> ncc::resolve_socket_path(const std::optional<std::string>& xdg_runtime_dir,
                                                                   const std::string& fallback_runtime_dir) {
    if (xdg_runtime_dir && !xdg_runtime_dir->empty()) {
        return cgrapht::Result<std::string, ncc::Error>::success(*xdg_runtime_dir + "/" + ncc::kSocketFileName);
    }

    const std::string reason = why_not_private(fallback_runtime_dir);
    if (!reason.empty()) {
        return no_socket_path("XDG_RUNTIME_DIR is not set and " + fallback_runtime_dir + " cannot be used (" +
                              reason + "); pass the socket path explicitly");
    }
    return cgrapht::Result<std::string, ncc::Error>::success(fallback_runtime_dir + "/" + ncc::kSocketFileName);
}

cgrapht::Result<std::string, ncc::Error> ncc::default_socket_path() {
    std::optional<std::string> xdg_runtime_dir;
    if (const char* value = std::getenv("XDG_RUNTIME_DIR"); value != nullptr) {
        xdg_runtime_dir = value;
    }
    return ncc::resolve_socket_path(xdg_runtime_dir, "/run/user/" + std::to_string(::getuid()));
}
