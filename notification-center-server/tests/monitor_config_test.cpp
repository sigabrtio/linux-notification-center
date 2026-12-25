#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "notification_center/monitor_config.hpp"

namespace {

    const std::vector<nc::NotificationSource> kNotifyOnly = {nc::NotificationSource::kNotify};
    const std::vector<nc::NotificationSource> kBoth = {nc::NotificationSource::kNotify,
                                                       nc::NotificationSource::kPortal};

}  // namespace

TEST_CASE("The built-in configuration records the portal on KDE only") {
    const nc::MonitorConfig config;
    CHECK(config.sources_for("KDE") == kBoth);
    CHECK(config.sources_for("GNOME") == kNotifyOnly);
    CHECK(config.sources_for("") == kNotifyOnly);
    CHECK(config.uses(nc::NotificationSource::kPortal));
}

TEST_CASE("Entries in the file replace the built-in ones of the same desktop") {
    const auto config = nc::MonitorConfig::from_json(R"({"monitor": {"kde": ["notify"], "Sway": []}})");
    CHECK(config.sources_for("KDE") == kNotifyOnly);
    CHECK(config.sources_for("sway").empty());
    CHECK(config.sources_for("GNOME") == kNotifyOnly);  // Still the built-in default.
    CHECK_FALSE(config.uses(nc::NotificationSource::kPortal));
    CHECK(nc::MonitorConfig::from_json("{}").sources_for("KDE") == kBoth);
}

TEST_CASE("The first listed desktop with an entry decides") {
    const auto config =
        nc::MonitorConfig::from_json(R"({"monitor": {"GNOME": ["notify", "portal"], "ubuntu": ["notify"]}})");
    CHECK(config.sources_for("ubuntu:GNOME") == kNotifyOnly);
    CHECK(config.sources_for("pop:GNOME") == kBoth);
    CHECK(config.sources_for("a:b") == kNotifyOnly);
}

TEST_CASE("Invalid configurations are refused") {
    for (const char* text : {"", "not json", "[]", R"({"moniter": {}})", R"({"monitor": []})",
                             R"({"monitor": {"KDE": "portal"}})", R"({"monitor": {"KDE": ["portl"]}})",
                             R"({"monitor": {"KDE": [1]}})", R"({"monitor": {"KDE": [], "default": []}})"}) {
        INFO(text);
        CHECK_THROWS_AS(nc::MonitorConfig::from_json(text), std::runtime_error);
    }
}

TEST_CASE("A configuration file is read, and errors name it") {
    CHECK_THROWS_AS(nc::MonitorConfig::from_file("/nonexistent/config.json"), std::runtime_error);

    const std::string path = (std::filesystem::temp_directory_path() / "nc-monitor-config-test.json").string();
    std::ofstream(path) << R"({"monitor": {"KDE": ["notify"]}})";
    CHECK(nc::MonitorConfig::from_file(path).sources_for("KDE") == kNotifyOnly);
    std::ofstream(path) << "{";
    try {
        nc::MonitorConfig::from_file(path);
        FAIL("no exception");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(path) != std::string::npos);
    }
    std::filesystem::remove(path);
}

TEST_CASE("XDG variables decide the default path and the desktop") {
    setenv("XDG_CONFIG_HOME", "/xdg", 1);
    CHECK(nc::MonitorConfig::default_path() == "/xdg/notification-center/config.json");
    unsetenv("XDG_CONFIG_HOME");
    setenv("HOME", "/home/me", 1);
    CHECK(nc::MonitorConfig::default_path() == "/home/me/.config/notification-center/config.json");

    setenv("XDG_CURRENT_DESKTOP", "ubuntu:GNOME", 1);
    CHECK(nc::current_desktop() == "ubuntu:GNOME");
}
