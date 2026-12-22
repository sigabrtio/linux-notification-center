include(Catch)

function(ncc_add_test name)
    add_executable(${name} ${name}.cpp)
    ncc_enable_warnings(${name})
    target_link_libraries(${name} PRIVATE ncc::client Catch2::Catch2WithMain ${ARGN})
    catch_discover_tests(${name})  # One CTest test per TEST_CASE.
endfunction()

ncc_add_test(version_test)
ncc_add_test(models_test)
ncc_add_test(socket_path_test)
# Against a fake HTTP server, so it also needs httplib directly.
ncc_add_test(client_test httplib::httplib)
