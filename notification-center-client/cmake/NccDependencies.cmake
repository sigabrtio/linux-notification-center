# Third-party dependencies, downloaded at configure time and pinned by checksum
# (the same versions the server pins in MODULE.bazel).
include(FetchContent)

# cgrapht: header-only; provides cgrapht::Result, used in the client library's public API.
FetchContent_Declare(cgrapht
    URL https://github.com/sigabrtio/cgrapht/releases/download/v1.1.0/cgrapht-1.1.0.tar.gz
    URL_HASH SHA256=9b50c842af575e8a19cc9624064512d82ea2ab354bf4684b79a97828dacc129f
    SOURCE_SUBDIR no-cmake-build)  # The archive has no CMake build: only fetch it.
FetchContent_MakeAvailable(cgrapht)
add_library(cgrapht INTERFACE)
add_library(cgrapht::cgrapht ALIAS cgrapht)
# SYSTEM: warnings from these headers are not ours to fix.
target_include_directories(cgrapht SYSTEM INTERFACE "${cgrapht_SOURCE_DIR}/headers")

# cpp-httplib: header-only HTTP client/server. We only talk over a Unix socket, so no TLS or
# compression, and therefore no OpenSSL/zlib/brotli/zstd.
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_NON_BLOCKING_GETADDRINFO OFF CACHE BOOL "" FORCE)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(httplib
    URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.67.0.tar.gz
    URL_HASH SHA256=be711ddaf7a3655d8f23aa5655709250b24d247aedd4b2629989d18b6164e5be
    SYSTEM)
FetchContent_MakeAvailable(httplib)

# nlohmann/json: header-only JSON.
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    SYSTEM)
FetchContent_MakeAvailable(nlohmann_json)

if(NCC_BUILD_TESTS)
    FetchContent_Declare(Catch2
        URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
        URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d
        SYSTEM)
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")  # For catch_discover_tests().
endif()
