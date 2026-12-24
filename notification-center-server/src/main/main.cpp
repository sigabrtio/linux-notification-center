// notification-centerd: records desktop notifications and serves them over a Unix socket.
//
// Meant to run as a systemd user service (Type=notify, see packaging/systemd/), but works the same
// from a terminal: it runs in the foreground, logs to stderr (glog) and exits cleanly on SIGTERM / Ctrl-C.
#include <signal.h>
#include <systemd/sd-daemon.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <glog/logging.h>

#include "notification_center/instance_lock.hpp"
#include "notification_center/monitor_config.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/version.hpp"

// File-local helpers (internal linkage).
namespace {

    struct Options {
        std::string db_path;
        std::string socket_path;
        std::string config_path;  // Empty: the default one, if it exists.
    };

    constexpr std::string_view kUsage =
        "Usage: notification-centerd [--db PATH] [--socket PATH] [--config PATH]\n"
        "\n"
        "  --db PATH      SQLite database (default: $XDG_STATE_HOME/notification-center/notifications.db,\n"
        "                 or ~/.local/state/notification-center/notifications.db)\n"
        "  --socket PATH  Unix socket for the API (default: $XDG_RUNTIME_DIR/notification-center.sock)\n"
        "  --config PATH  What to record on which desktop (default: $XDG_CONFIG_HOME/notification-center/config.json,\n"
        "                 or ~/.config/notification-center/config.json, if it exists)\n"
        "  --version      Print the version and exit\n"
        "  --help         Print this help and exit\n";

    std::string default_db_path() {
        std::filesystem::path state_dir;
        if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && *xdg != '\0') {
            state_dir = xdg;
        } else if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            state_dir = std::filesystem::path(home) / ".local" / "state";
        } else {
            throw std::runtime_error("neither XDG_STATE_HOME nor HOME is set; pass --db");
        }
        return (state_dir / "notification-center" / "notifications.db").string();
    }

    // Returns false if the program should exit successfully right away (--help, --version).
    bool parse_args(int argc, char** argv, Options& options) {
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--help") {
                std::cout << kUsage;
                return false;
            }
            if (arg == "--version") {
                std::cout << "notification-centerd " << nc::version() << "\n";
                return false;
            }
            if ((arg == "--db" || arg == "--socket") && i + 1 < argc) {
                (arg == "--db" ? options.db_path : options.socket_path) = argv[++i];
                continue;
            }
            if (arg == "--config" && i + 1 < argc) {
                options.config_path = argv[++i];
                continue;
            }
            throw std::invalid_argument("unknown or incomplete argument: " + std::string(arg));
        }
        if (options.db_path.empty()) {
            options.db_path = default_db_path();
        }
        if (options.socket_path.empty()) {
            options.socket_path = nc::NotificationCenterServer::default_socket_path();
        }
        return true;
    }

    // A file named with --config must exist; the default one need not.
    nc::MonitorConfig load_config(const std::string& config_path) {
        const std::string path = config_path.empty() ? nc::MonitorConfig::default_path() : config_path;
        if (config_path.empty() && (path.empty() || !std::filesystem::exists(path))) {
            LOG(INFO) << "No configuration file; using the built-in configuration";
            return nc::MonitorConfig();
        }
        LOG(INFO) << "Configuration: " << path;
        return nc::MonitorConfig::from_file(path);
    }

    // The database directory holds private data: create it readable by the user only.
    void ensure_parent_directory(const std::string& file_path) {
        const auto dir = std::filesystem::path(file_path).parent_path();
        if (dir.empty() || std::filesystem::exists(dir)) {
            return;
        }
        std::filesystem::create_directories(dir);
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
    }

}  // namespace

int main(int argc, char** argv) {
    // Log lines go to stderr: the terminal, or the journal under systemd. (glog's default is files
    // in /tmp.) Usage and --version output stay plain text on stdout/stderr.
    FLAGS_logtostderr = true;
    google::InitGoogleLogging(argv[0]);

    // Block the stop signals before any thread starts, so every thread inherits the mask and
    // the signals are delivered only to the sigwait() below.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGTERM);
    sigaddset(&stop_signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);

    try {
        Options options;
        if (!parse_args(argc, argv, options)) {
            return EXIT_SUCCESS;
        }

        const nc::MonitorConfig config = load_config(options.config_path);
        ensure_parent_directory(options.db_path);
        // One daemon per database: a second one would record every notification again. Taken before
        // anything else is opened, and held until main returns (destroyed after the server and db).
        nc::InstanceLock instance_lock(options.db_path + ".lock");

        // WAL keeps readers and the writer from blocking each other and survives crashes well.
        nc::SqliteWrapper db(options.db_path, "PRAGMA journal_mode = WAL;" + nc::notifications_schema());
        nc::upgrade_notifications_schema(db);

        nc::NotificationCenterServer server(db, options.socket_path, config);
        server.start();

        LOG(INFO) << "notification-centerd " << nc::version() << ": database " << options.db_path << ", listening on "
                  << options.socket_path;
        const std::string status = "STATUS=Listening on " + options.socket_path;
        sd_notify(0, ("READY=1\n" + status).c_str());  // No-op when not started by systemd.

        int signal_number = 0;
        sigwait(&stop_signals, &signal_number);

        sd_notify(0, "STOPPING=1\nSTATUS=Shutting down");
        LOG(INFO) << "Received " << strsignal(signal_number) << ", shutting down";
        server.stop();
        return EXIT_SUCCESS;
    } catch (const std::invalid_argument& e) {
        std::cerr << "notification-centerd: " << e.what() << "\n\n" << kUsage;
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        LOG(ERROR) << e.what();
        sd_notifyf(0, "STATUS=Failed: %s", e.what());
        return EXIT_FAILURE;
    }
}
