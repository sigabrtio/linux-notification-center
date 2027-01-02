#include "notification_center/monitor_config.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

nc::MonitorConfig nc::MonitorConfig::from_file(const std::string& path) {
    std::ifstream file(path);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file.is_open() || file.bad()) {
        throw std::runtime_error("cannot read the configuration file " + path);
    }
    try {
        return nc::MonitorConfig::from_json(text);
    } catch (const std::runtime_error& e) {
        throw std::runtime_error("configuration file " + path + ": " + e.what());
    }
}

nc::MonitorConfig nc::MonitorConfig::from_json(const std::string& text) {
    const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
    if (!root.is_object()) {
        throw std::runtime_error("not a JSON object");
    }
    nc::MonitorConfig config;
    for (const auto& [key, value] : root.items()) {
        if (key != "portal_enabled" && key != "notify_enabled") {
            throw std::runtime_error("unknown setting \"" + key + "\" (known: \"portal_enabled\", \"notify_enabled\")");
        }
        if (!value.is_boolean()) {
            throw std::runtime_error("\"" + key + "\" must be true or false");
        }
        (key == "portal_enabled" ? config.portal_enabled : config.notify_enabled) = value.get<bool>();
    }
    return config;
}

std::string nc::MonitorConfig::default_path() {
    std::filesystem::path config_dir;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
        config_dir = xdg;
    } else if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        config_dir = std::filesystem::path(home) / ".config";
    } else {
        return "";
    }
    return (config_dir / "notification-center" / "config.json").string();
}
