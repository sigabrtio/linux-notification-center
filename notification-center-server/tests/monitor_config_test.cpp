#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "notification_center/monitor_config.hpp"

TEST_CASE("Both sources are enabled unless the file says otherwise") {
    CHECK(nc::MonitorConfig().portal_enabled);
    CHECK(nc::MonitorConfig().notify_enabled);

    const auto empty = nc::MonitorConfig::from_json("{}");
    CHECK(empty.portal_enabled);
    CHECK(empty.notify_enabled);

    const auto no_portal = nc::MonitorConfig::from_json(R"({"portal_enabled": false})");
    CHECK_FALSE(no_portal.portal_enabled);
    CHECK(no_portal.notify_enabled);

    const auto no_notify = nc::MonitorConfig::from_json(R"({"portal_enabled": true, "notify_enabled": false})");
    CHECK(no_notify.portal_enabled);
    CHECK_FALSE(no_notify.notify_enabled);
}

TEST_CASE("Invalid configurations are refused") {
    for (const char* text : {"", "not json", "[]", R"({"portal_enable": true})", R"({"portal_enabled": "true"})",
                             R"({"notify_enabled": 1})", R"({"notify_enabled": null})", R"({"monitor": {}})"}) {
        INFO(text);
        CHECK_THROWS_AS(nc::MonitorConfig::from_json(text), std::runtime_error);
    }
}

TEST_CASE("A configuration file is read, and errors name it") {
    CHECK_THROWS_AS(nc::MonitorConfig::from_file("/nonexistent/config.json"), std::runtime_error);

    const std::string path = (std::filesystem::temp_directory_path() / "nc-monitor-config-test.json").string();
    std::ofstream(path) << R"({"portal_enabled": false})";
    CHECK_FALSE(nc::MonitorConfig::from_file(path).portal_enabled);
    std::ofstream(path) << "{";
    try {
        nc::MonitorConfig::from_file(path);
        FAIL("no exception");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(path) != std::string::npos);
    }
    std::filesystem::remove(path);
}

TEST_CASE("XDG variables decide the default path") {
    setenv("XDG_CONFIG_HOME", "/xdg", 1);
    CHECK(nc::MonitorConfig::default_path() == "/xdg/notification-center/config.json");
    unsetenv("XDG_CONFIG_HOME");
    setenv("HOME", "/home/me", 1);
    CHECK(nc::MonitorConfig::default_path() == "/home/me/.config/notification-center/config.json");
}
