cmake_minimum_required(VERSION 3.20)

project(gmsl_collector
    VERSION 1.0.0
    DESCRIPTION "Simulated GMSL multi-channel video & sensor collector"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GMSL_BUILD_TESTS        "Build unit and integration tests"                    ON)
option(GMSL_BUNDLE_X264        "Build libx264 from source when it is not installed"  ON)
option(GMSL_ENABLE_SANITIZERS  "Build with AddressSanitizer + UBSan"                 OFF)
option(GMSL_ENABLE_TSAN        "Build with ThreadSanitizer"                          OFF)
option(GMSL_ENABLE_COVERAGE    "Count executed lines for gcov (scripts/coverage.py)"  OFF)
option(GMSL_ENABLE_TLS         "MQTT over TLS and HTTPS status reports (needs OpenSSL 3)" OFF)

if(GMSL_ENABLE_SANITIZERS AND GMSL_ENABLE_TSAN)
    message(FATAL_ERROR "ASan and TSan cannot be combined; use separate build trees")
endif()
if(GMSL_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
if(GMSL_ENABLE_COVERAGE)
    add_compile_options(--coverage -fprofile-update=atomic)  # atomic: the pipeline is multithreaded
    add_link_options(--coverage)
endif()
if(GMSL_ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
    # GCC < 12 lacks the pthread_cond_clockwait interceptor -> false positives.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 12)
        set(GMSL_TSAN_SHIM ${CMAKE_CURRENT_SOURCE_DIR}/cmake/tsan_clockwait_shim.c)
    endif()
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(Dependencies)

add_subdirectory(src)

if(GMSL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
