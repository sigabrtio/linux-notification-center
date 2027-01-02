# notification-center-client: the client library and the KDE app.
#
#   cmake --preset debug              # configure (see CMakePresets.json)
#   cmake --build --preset debug      # build
#   ctest --preset debug              # test
#
# Built with CMake rather than Bazel (unlike the server) because the KDE app needs Qt's and KDE's
# CMake tooling; the client and server only share the socket protocol, not code.
cmake_minimum_required(VERSION 3.25)

project(notification_center_client
    VERSION 0.2.1  # x-release-please-version
    DESCRIPTION "Clients for notification-centerd"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Qt requires position-independent code, and the static client library is linked into the Qt app.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# For clangd and other tools; the presets put it in the build directory.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(NCC_BUILD_TESTS "Build the client library's tests" ON)
option(NCC_BUILD_QT "Build the KDE app (needs Qt 6, KDE Frameworks 6 and Kirigami)" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(NccWarnings)

if(NCC_BUILD_QT)
    # KDE's install layout. Here rather than in qt/ because it must be set up before anything
    # includes GNUInstallDirs (the downloaded dependencies do).
    find_package(ECM 6.0 NO_MODULE)
    if(NOT ECM_FOUND)
        message(FATAL_ERROR
            "The KDE app needs extra-cmake-modules, Qt 6 and KDE Frameworks 6 (see README.md). "
            "Configure with the \"lib-only\" preset to build just the library.")
    endif()
    list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
    include(KDEInstallDirs)
endif()
include(NccDependencies)

if(NCC_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(lib)
if(NCC_BUILD_QT)
    add_subdirectory(qt)
endif()
