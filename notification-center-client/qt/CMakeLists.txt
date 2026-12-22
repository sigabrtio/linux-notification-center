# The KDE app: Qt 6 + Kirigami. Needs the Qt and KDE Frameworks development packages; to build
# only the library and CLI without them, use the "lib-only" preset (or -DNCC_BUILD_QT=OFF).
# ECM and KDEInstallDirs are set up in the top-level CMakeLists.txt. (KDECMakeSettings is left
# out: it is aimed at KDE's own repositories, e.g. fetching translations from KDE's servers.)
include(ECMFindQmlModule)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Qml Quick QuickControls2 Concurrent)
find_package(KF6 6.0 REQUIRED COMPONENTS Kirigami CoreAddons I18n Config DBusAddons StatusNotifierItem KIO Service GuiAddons)
# QML-only modules have no CMake package; this checks they are installed.
ecm_find_qmlmodule(org.kde.kirigamiaddons.formcard 1.0)

qt_standard_project_setup(REQUIRES 6.8)

# The app's identity: D-Bus name (single instance), Wayland app id and .desktop file name.
# Reverse-DNS of a domain you control. This is the only place it is set.
set(NCC_APP_ID "org.example.notificationcenter" CACHE STRING "Reverse-DNS application id")
string(REPLACE "." ";" app_id_parts "${NCC_APP_ID}")
list(POP_BACK app_id_parts NCC_APP_COMPONENT)   # notificationcenter
list(REVERSE app_id_parts)
list(JOIN app_id_parts "." NCC_APP_DOMAIN)      # example.org

add_subdirectory(src)
if(NCC_BUILD_TESTS)
    add_subdirectory(tests)
endif()

configure_file(app.desktop.in "${CMAKE_CURRENT_BINARY_DIR}/${NCC_APP_ID}.desktop" @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/${NCC_APP_ID}.desktop" DESTINATION ${KDE_INSTALL_APPDIR})
