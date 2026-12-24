#include "notification_center/monitor_config.hpp"

#include <systemd/sd-login.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

// File-local helpers (internal linkage).
namespace {

    constexpr const char* kDefaultDesktop = "default";

    // ASCII only: desktop names are.
    std::string lower_case(std::string_view text) {
        std::string lower(text);
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        return lower;
    }

    std::vector<nc::NotificationSource> read_sources(const std::string& desktop, const nlohmann::json& names) {
        if (!names.is_array()) {
            throw std::runtime_error("\"monitor\" entry \"" + desktop + "\" must be a list of sources");
        }
        std::vector<nc::NotificationSource> sources;
        for (const nlohmann::json& name : names) {
            const auto source = name.is_string() ? nc::notification_source_from_string(name.get<std::string>())
                                                 : std::optional<nc::NotificationSource>();
            if (!source) {
                throw std::runtime_error("unknown source " + name.dump() + " for \"" + desktop +
                                         "\" (known: \"notify\", \"portal\")");
            }
            sources.push_back(*source);
        }
        return sources;
    }

}  // namespace

std::string_view nc::to_string(nc::NotificationSource source) {
    switch (source) {
        case nc::NotificationSource::kNotify:
            return "notify";
        case nc::NotificationSource::kPortal:
            return "portal";
    }
    return "unknown";
}

std::optional<nc::NotificationSource> nc::notification_source_from_string(std::string_view value) {
    for (const nc::NotificationSource source : {nc::NotificationSource::kNotify, nc::NotificationSource::kPortal}) {
        if (value == nc::to_string(source)) {
            return source;
        }
    }
    return std::nullopt;
}

// Portal only on KDE: Plasma handles portal notifications itself, while on other desktops the portal
// may pass them on as Notify calls, which would record them twice.
nc::MonitorConfig::MonitorConfig()
    : sources_by_desktop_{
          {kDefaultDesktop, {nc::NotificationSource::kNotify}},
          {"kde", {nc::NotificationSource::kNotify, nc::NotificationSource::kPortal}},
      } {}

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
        if (key != "monitor") {
            throw std::runtime_error("unknown setting \"" + key + "\"");
        }
        if (!value.is_object()) {
            throw std::runtime_error("\"monitor\" must be an object of desktop names");
        }
        for (const auto& [desktop, names] : value.items()) {
            config.sources_by_desktop_[lower_case(desktop)] = read_sources(desktop, names);
        }
    }
    if (!config.uses(nc::NotificationSource::kNotify) && !config.uses(nc::NotificationSource::kPortal)) {
        throw std::runtime_error("no desktop has any source, so nothing would be recorded");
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

const std::vector<nc::NotificationSource>& nc::MonitorConfig::sources_for(std::string_view desktop) const {
    while (!desktop.empty()) {
        const std::size_t colon = desktop.find(':');
        const auto entry = sources_by_desktop_.find(lower_case(desktop.substr(0, colon)));
        if (entry != sources_by_desktop_.end()) {
            return entry->second;
        }
        desktop = colon == std::string_view::npos ? std::string_view() : desktop.substr(colon + 1);
    }
    return sources_by_desktop_.at(kDefaultDesktop);
}

bool nc::MonitorConfig::uses(nc::NotificationSource source) const {
    return std::any_of(sources_by_desktop_.begin(), sources_by_desktop_.end(), [source](const auto& entry) {
        return std::find(entry.second.begin(), entry.second.end(), source) != entry.second.end();
    });
}

std::optional<std::string> nc::current_desktop() {
    if (const char* desktop = std::getenv("XDG_CURRENT_DESKTOP"); desktop != nullptr && *desktop != '\0') {
        return desktop;
    }
    std::optional<std::string> found;
    char* session = nullptr;
    if (sd_uid_get_display(getuid(), &session) >= 0) {
        char* desktop = nullptr;
        if (sd_session_get_desktop(session, &desktop) >= 0) {
            found = desktop;
            std::free(desktop);
        }
        std::free(session);
    }
    return found;
}
