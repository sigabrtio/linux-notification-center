#include "notification_center/desktop_file.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// File-local helpers (internal linkage).
namespace {

    // Where desktop files are looked for, most important first (XDG Base Directory spec).
    std::vector<std::filesystem::path> data_dirs() {
        std::vector<std::filesystem::path> dirs;
        const char* data_home = std::getenv("XDG_DATA_HOME");
        const char* home = std::getenv("HOME");
        if (data_home != nullptr && *data_home != '\0') {
            dirs.emplace_back(data_home);
        } else if (home != nullptr && *home != '\0') {
            dirs.push_back(std::filesystem::path(home) / ".local" / "share");
        }
        const char* listed = std::getenv("XDG_DATA_DIRS");
        std::istringstream list(listed != nullptr && *listed != '\0' ? listed : "/usr/local/share:/usr/share");
        for (std::string dir; std::getline(list, dir, ':');) {
            if (!dir.empty()) {
                dirs.emplace_back(dir);
            }
        }
        return dirs;
    }

    std::string_view trimmed(std::string_view text) {
        const std::size_t first = text.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) {
            return {};
        }
        return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
    }

    // "Name" in the [Desktop Entry] group; empty if absent.
    std::string read_name(std::istream& file) {
        bool in_entry = false;
        for (std::string line; std::getline(file, line);) {
            const std::string_view text = trimmed(line);
            if (text.starts_with('[')) {
                in_entry = text == "[Desktop Entry]";
                continue;
            }
            const std::size_t equals = text.find('=');
            if (in_entry && equals != std::string_view::npos && trimmed(text.substr(0, equals)) == "Name") {
                return std::string(trimmed(text.substr(equals + 1)));
            }
        }
        return "";
    }

}  // namespace

std::string nc::app_name_for_id(const std::string& app_id) {
    // The id becomes a file name: accept nothing that could lead elsewhere.
    if (app_id.empty() || app_id.find('/') != std::string::npos) {
        return app_id;
    }
    for (const std::filesystem::path& dir : data_dirs()) {
        std::ifstream file(dir / "applications" / (app_id + ".desktop"));
        if (file.is_open()) {
            const std::string name = read_name(file);
            return name.empty() ? app_id : name;
        }
    }
    return app_id;
}
