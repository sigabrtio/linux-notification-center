// notification-centerd: records desktop notifications and serves them over a Unix socket.
//
// Meant to run as a systemd user service (Type=notify, see packaging/systemd/), but works the same
// from a terminal: it runs in the foreground, logs to stderr (glog) and exits cleanly on SIGTERM / Ctrl-C.
#include <signal.h>
#include <systemd/sd-daemon.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

#include <glog/logging.h>

#include "notification_center/instance_lock.hpp"
#include "notification_center/monitor_config.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/server.hpp"
#include "notification_center/utils.hpp"
#include "notification_center/version.hpp"

using namespace nc::utils;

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
        if (options.replace) {
            nc::InstanceLock::stop_holder(options.db_path + ".lock", std::chrono::seconds(10));
        }
        nc::InstanceLock instance_lock(options.db_path + ".lock");

        ensure_private_file(options.db_path);
        // WAL keeps readers and the writer from blocking each other and survives crashes well.
        nc::SqliteWrapper db(options.db_path, "PRAGMA journal_mode = WAL;" + nc::notifications_schema());
        nc::upgrade_notifications_schema(db);

        std::atomic<bool> bus_lost = false;  // Outlives the server, whose threads set it.
        nc::NotificationCenterServer server(db, options.socket_path, config);
        // Without the bus nothing is recorded, so stop with an error: systemd then starts the daemon again.
        // The signal wakes the sigwait() below.
        server.on_bus_lost([&bus_lost] {
            bus_lost = true;
            ::kill(::getpid(), SIGTERM);
        });
        server.start();

        LOG(INFO) << "notification-centerd " << nc::version() << ": database " << options.db_path << ", listening on "
                  << options.socket_path;
        const std::string status = "STATUS=Listening on " + options.socket_path;
        sd_notify(0, ("READY=1\n" + status).c_str());  // No-op when not started by systemd.

        int signal_number = 0;
        sigwait(&stop_signals, &signal_number);

        sd_notify(0, "STOPPING=1\nSTATUS=Shutting down");
        if (bus_lost) {
            LOG(ERROR) << "Lost the session bus, shutting down";
        } else {
            LOG(INFO) << "Received " << strsignal(signal_number) << ", shutting down";
        }
        server.stop();
        if (bus_lost) {
            return EXIT_FAILURE;
        }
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
