#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "notification_center/desktop_file.hpp"

TEST_CASE("An app's name comes from its desktop file") {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "nc-desktop-file-test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "home" / "applications");
    std::filesystem::create_directories(root / "system" / "applications");
    setenv("XDG_DATA_HOME", (root / "home").c_str(), 1);
    setenv("XDG_DATA_DIRS", ("/nonexistent:" + (root / "system").string()).c_str(), 1);

    std::ofstream(root / "system" / "applications" / "clion_clion.desktop")
        << "# comment\n[Desktop Action new]\nName=New window\n[Desktop Entry]\nName[de]=Anders\nName = CLion \n";
    CHECK(nc::app_name_for_id("clion_clion") == "CLion");

    // The user's own file comes first.
    std::ofstream(root / "home" / "applications" / "clion_clion.desktop") << "[Desktop Entry]\nName=My CLion\n";
    CHECK(nc::app_name_for_id("clion_clion") == "My CLion");

    // Without a file or a name, or with an id that is not a plain file name: the id.
    std::ofstream(root / "home" / "applications" / "nameless.desktop") << "[Desktop Entry]\nIcon=x\n";
    CHECK(nc::app_name_for_id("nameless") == "nameless");
    CHECK(nc::app_name_for_id("org.example.Missing") == "org.example.Missing");
    CHECK(nc::app_name_for_id("../applications/clion_clion") == "../applications/clion_clion");
    CHECK(nc::app_name_for_id("").empty());

    std::filesystem::remove_all(root);
}
