# Qt Test (QTest) rather than Catch2 here: QAbstractItemModelTester and QSignalSpy report through
# it, and it is what Qt/KDE code is usually tested with.
find_package(Qt6 REQUIRED COMPONENTS Test)

# A test of one or more backend classes, compiled from their sources.
function(ncc_add_qt_test name)
    add_executable(${name} ${name}.cpp ${ARGN})
    ncc_enable_warnings(${name})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
    target_link_libraries(${name} PRIVATE ncc::client Qt6::Core Qt6::Qml Qt6::Test KF6::ConfigCore)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

set(icon_sources ../src/backend/icon_source.hpp ../src/backend/icon_source.cpp)
set(markup_sources ../src/backend/markup.hpp ../src/backend/markup.cpp)
set(click_sources ../src/backend/click_target.hpp ../src/backend/click_target.cpp ${markup_sources})
set(model_sources ../src/backend/notification_model.hpp ../src/backend/notification_model.cpp ${icon_sources} ${click_sources})
ncc_add_qt_test(notification_model_test ${model_sources})
ncc_add_qt_test(notification_section_test ${model_sources}
    ../src/backend/notification_section.hpp ../src/backend/notification_section.cpp)
ncc_add_qt_test(icon_source_test ${icon_sources})
ncc_add_qt_test(click_target_test ${click_sources})
ncc_add_qt_test(markup_test ${markup_sources})
ncc_add_qt_test(apps_model_test ../src/backend/apps_model.hpp ../src/backend/apps_model.cpp ${icon_sources})
set(autostart_sources ../src/backend/autostart_file.hpp ../src/backend/autostart_file.cpp)
ncc_add_qt_test(autostart_file_test ${autostart_sources})
ncc_add_qt_test(daemon_launcher_test ../src/backend/daemon_launcher.hpp ../src/backend/daemon_launcher.cpp ${autostart_sources})
