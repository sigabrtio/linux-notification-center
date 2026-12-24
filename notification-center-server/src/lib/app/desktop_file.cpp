#include "notification_center/desktop_file.hpp"

#include <filesystem>
#include <fstream>
#include <string>

#include "notification_center/utils.hpp"

using namespace nc::utils;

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
