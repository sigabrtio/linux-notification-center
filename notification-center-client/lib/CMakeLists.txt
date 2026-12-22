# The client library. Consumers link ncc::client and include "notification_center_client/<header>.hpp".
add_library(ncc_client STATIC
    src/client.cpp
    src/models.cpp
    src/socket_path.cpp
    src/version.cpp)
add_library(ncc::client ALIAS ncc_client)
ncc_enable_warnings(ncc_client)

target_include_directories(ncc_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/headers")
target_link_libraries(ncc_client
    PUBLIC cgrapht::cgrapht                        # In the public headers (cgrapht::Result).
    PRIVATE httplib::httplib nlohmann_json::nlohmann_json)

if(NCC_BUILD_TESTS)
    add_subdirectory(tests)
endif()
