#pragma once

#include <optional>
#include <string>

#include "notification_center_client/models.hpp"

namespace ncc {

    // File name of the server's API socket inside the runtime directory.
    inline constexpr const char* kSocketFileName = "notification-center.sock";

    // Where the server listens by default: $XDG_RUNTIME_DIR/notification-center.sock.
    //
    // When XDG_RUNTIME_DIR is unset (e.g. under sudo or cron), falls back to /run/user/<uid> if that
    // directory belongs to the current user and is private to them (mode 0700), which is what
    // systemd-logind creates. Never falls back to a shared directory such as /tmp.
    // Fails with ErrorKind::kNoSocketPath when neither applies.
    cgrapht::Result<std::string, Error> default_socket_path();

    // The rule behind default_socket_path(), with its inputs passed in (for tests):
    // xdg_runtime_dir is the value of XDG_RUNTIME_DIR (nullopt or empty when unset);
    // fallback_runtime_dir is the directory to try instead, normally /run/user/<uid>.
    cgrapht::Result<std::string, Error> resolve_socket_path(const std::optional<std::string>& xdg_runtime_dir,
                                                            const std::string& fallback_runtime_dir);

}
