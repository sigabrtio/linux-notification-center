configure_file(app_info.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/app_info.hpp" @ONLY)

qt_add_executable(notification_center main.cpp tray_icon.hpp tray_icon.cpp)
set_target_properties(notification_center PROPERTIES
    OUTPUT_NAME notification-center
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
ncc_enable_warnings(notification_center)

# The app's QML module: C++ types marked QML_ELEMENT and the .qml files, compiled ahead of time.
# "import NotificationCenter" in QML.
qt_add_qml_module(notification_center
    URI NotificationCenter
    VERSION 1.0
    # The import scan finds QML plugins to link statically; Qt here is shared and loads them at
    # run time, so skip it.
    NO_IMPORT_SCAN
    SOURCES
        backend/autostart_file.hpp backend/autostart_file.cpp
        backend/daemon_launcher.hpp backend/daemon_launcher.cpp
        backend/notification_backend.hpp backend/notification_backend.cpp
        backend/notification_model.hpp backend/notification_model.cpp
        backend/notification_section.hpp backend/notification_section.cpp
        backend/icon_source.hpp backend/icon_source.cpp
        backend/click_target.hpp backend/click_target.cpp
        backend/markup.hpp backend/markup.cpp
        backend/apps_model.hpp backend/apps_model.cpp
    QML_FILES
        qml/Main.qml
        qml/OverviewPage.qml
        qml/OverviewSection.qml
        qml/CategoryPage.qml
        qml/PageHeader.qml
        qml/AboutAppPage.qml
        qml/AppsPage.qml
        qml/AppPage.qml
        qml/NotificationEntry.qml
        qml/NotificationDelegate.qml
        qml/SettingsPage.qml)

# Put the .qml files at the module's root, so "Main" is "Main.qml" rather than "qml/Main.qml".
foreach(qml_file Main OverviewPage OverviewSection CategoryPage PageHeader AboutAppPage AppsPage AppPage NotificationEntry NotificationDelegate SettingsPage)
    set_source_files_properties(qml/${qml_file}.qml PROPERTIES QT_RESOURCE_ALIAS ${qml_file}.qml)
endforeach()

# Settings, declared in settings/*.kcfg; generates the NotificationCenterConfig class.
kconfig_add_kcfg_files(notification_center GENERATE_MOC settings/notification_center_config.kcfgc)

target_include_directories(notification_center PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    # Qt's generated QML type registration includes QML_ELEMENT headers by file name only.
    "${CMAKE_CURRENT_SOURCE_DIR}/backend"
    "${CMAKE_CURRENT_BINARY_DIR}")  # The generated notification_center_config.h.

target_link_libraries(notification_center PRIVATE
    ncc::client
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Concurrent
    KF6::CoreAddons
    KF6::I18n
    KF6::I18nQml
    KF6::ConfigCore
    KF6::ConfigGui
    KF6::DBusAddons
    KF6::KIOGui      # OpenUrlJob, ApplicationLauncherJob: opening what a notification is about.
    KF6::KIOWidgets  # Their dialogs (which app opens a file type).
    KF6::Service     # Finding an app by its .desktop file or name.
    KF6::GuiAddons   # KJobWindows: the window a launch is on behalf of (Wayland activation).
    KF6::StatusNotifierItem)

install(TARGETS notification_center ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})
