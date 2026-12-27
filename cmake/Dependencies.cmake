# Third-party dependencies.
#
# Policy: prefer what is installed on the system (apt / vcpkg / Docker image),
# fall back to a pinned download so a clean machine without root can still build.

include(FetchContent)
find_package(Threads REQUIRED)

# --- nlohmann_json (config, status payloads, control commands) --------------
find_package(nlohmann_json 3.10 QUIET)
if(NOT nlohmann_json_FOUND)
    message(STATUS "nlohmann_json not found on system -> fetching v3.11.3")
    FetchContent_Declare(nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# --- OpenSSL (optional: MQTT over TLS, HTTPS) ---------------------------------
if(GMSL_ENABLE_TLS)
    find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
endif()

# --- libcurl (status reports over HTTP/HTTPS) -----------------------------------
# Optional: without it the status client falls back to cpp-httplib.
find_package(CURL 7.68 QUIET)
if(CURL_FOUND)
    message(STATUS "libcurl ${CURL_VERSION_STRING}: status reports use libcurl")
else()
    message(STATUS "libcurl not found (libcurl4-openssl-dev): status reports use cpp-httplib")
endif()

# --- OpenCV (webcam input through cv::VideoCapture) ------------------------------
# Optional: without it ffmpeg reads the webcam. Looked up by file, as the three
# modules can be installed without the package that holds OpenCVConfig.cmake.
find_path(OPENCV_INCLUDE_DIR opencv2/videoio.hpp PATH_SUFFIXES opencv4)
set(OPENCV_LIBRARIES)
foreach(module videoio imgproc core)
    find_library(OPENCV_${module}_LIBRARY opencv_${module})
    list(APPEND OPENCV_LIBRARIES ${OPENCV_${module}_LIBRARY})
endforeach()
if(OPENCV_INCLUDE_DIR AND OPENCV_videoio_LIBRARY AND OPENCV_imgproc_LIBRARY AND OPENCV_core_LIBRARY)
    message(STATUS "OpenCV found: webcams use cv::VideoCapture (${OPENCV_videoio_LIBRARY})")
    add_library(gmsl_opencv INTERFACE)
    target_include_directories(gmsl_opencv SYSTEM INTERFACE ${OPENCV_INCLUDE_DIR})
    target_link_libraries(gmsl_opencv INTERFACE ${OPENCV_LIBRARIES})
else()
    message(STATUS "OpenCV not found (libopencv-videoio-dev libopencv-imgproc-dev): webcams use ffmpeg")
endif()

# --- cpp-httplib (HTTP status reporting client; test server) ----------------
# Older versions have known security holes (header injection, CVE-2026-45372).
find_package(httplib 0.73 QUIET)
if(NOT httplib_FOUND)
    message(STATUS "cpp-httplib not found on system -> fetching v0.73.0")
    set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
    set(HTTPLIB_REQUIRE_OPENSSL ${GMSL_ENABLE_TLS} CACHE BOOL "" FORCE)
    set(HTTPLIB_USE_ZLIB_IF_AVAILABLE    OFF CACHE BOOL "" FORCE)
    set(HTTPLIB_USE_BROTLI_IF_AVAILABLE  OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(httplib
        URL https://github.com/yhirose/cpp-httplib/archive/refs/tags/v0.73.0.tar.gz)
    FetchContent_MakeAvailable(httplib)
endif()

# --- libx264 (H.264 encoding) -------------------------------------------------
# Resolution order: pkg-config -> plain find_library -> build pinned source.
add_library(gmsl_x264 INTERFACE)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(X264 QUIET IMPORTED_TARGET x264)
endif()

if(X264_FOUND)
    message(STATUS "libx264 found via pkg-config (${X264_VERSION})")
    target_link_libraries(gmsl_x264 INTERFACE PkgConfig::X264)
else()
    find_path(X264_INCLUDE_DIR x264.h)
    find_library(X264_LIBRARY x264)
    if(X264_INCLUDE_DIR AND X264_LIBRARY)
        message(STATUS "libx264 found: ${X264_LIBRARY}")
        target_include_directories(gmsl_x264 INTERFACE ${X264_INCLUDE_DIR})
        target_link_libraries(gmsl_x264 INTERFACE ${X264_LIBRARY})
    elseif(GMSL_BUNDLE_X264)
        include(ExternalProject)
        # Pinned commit of the x264 'stable' branch.
        set(X264_COMMIT b35605ace3ddf7c1a5d67a2eb553f034aef41d55)
        set(X264_PREFIX ${CMAKE_BINARY_DIR}/_deps/x264-install)

        find_program(NASM_EXECUTABLE nasm)
        if(NASM_EXECUTABLE)
            set(X264_ASM_FLAG "")
            message(STATUS "libx264 not installed -> building ${X264_COMMIT} with nasm (${NASM_EXECUTABLE})")
        else()
            set(X264_ASM_FLAG --disable-asm)
            message(WARNING "libx264 not installed and nasm missing -> building x264 WITHOUT assembly "
                            "(much slower; install nasm or libx264-dev for real-time 2MP x4)")
        endif()

        # $(MAKE) shares the parent jobserver under Makefile generators;
        # other generators (Ninja) get an explicit job count.
        if(CMAKE_GENERATOR MATCHES "Make")
            set(X264_MAKE $(MAKE))
        else()
            include(ProcessorCount)
            ProcessorCount(X264_JOBS)
            set(X264_MAKE make -j${X264_JOBS})
        endif()

        ExternalProject_Add(x264_external
            URL https://code.videolan.org/videolan/x264/-/archive/${X264_COMMIT}/x264-${X264_COMMIT}.tar.bz2
            PREFIX ${CMAKE_BINARY_DIR}/_deps/x264
            CONFIGURE_COMMAND <SOURCE_DIR>/configure
                --prefix=${X264_PREFIX}
                --enable-static --enable-pic --disable-cli
                --bit-depth=8 --chroma-format=420
                ${X264_ASM_FLAG}
            BUILD_COMMAND ${X264_MAKE}
            INSTALL_COMMAND ${X264_MAKE} install-lib-static
            BUILD_IN_SOURCE ON
            BUILD_BYPRODUCTS ${X264_PREFIX}/lib/libx264.a
            DOWNLOAD_EXTRACT_TIMESTAMP ON)

        file(MAKE_DIRECTORY ${X264_PREFIX}/include)
        add_dependencies(gmsl_x264 x264_external)
        target_include_directories(gmsl_x264 INTERFACE ${X264_PREFIX}/include)
        target_link_libraries(gmsl_x264 INTERFACE ${X264_PREFIX}/lib/libx264.a Threads::Threads m dl)
    else()
        message(FATAL_ERROR "libx264 not found. Install libx264-dev or configure with -DGMSL_BUNDLE_X264=ON")
    endif()
endif()

# --- GoogleTest ---------------------------------------------------------------
if(GMSL_BUILD_TESTS)
    find_package(GTest 1.11 QUIET)
    if(NOT GTest_FOUND)
        message(STATUS "GoogleTest not found on system -> fetching v1.15.2")
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz)
        FetchContent_MakeAvailable(googletest)
    endif()
endif()
