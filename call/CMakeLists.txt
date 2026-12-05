cmake_minimum_required(VERSION 3.22)
project(porchlight_call C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)

# The program needs GStreamer and the KVS WebRTC SDK; the tests need neither.
# Off for a machine that has only a compiler, which is how the pure parts stay
# checkable anywhere - the same split as porchlightd's core.
option(PORCHLIGHT_CALL_PROGRAM "Build porchlight-call itself (needs GStreamer and the KVS WebRTC SDK)" ON)
option(PORCHLIGHT_CALL_TESTS "Build the unit tests" ON)

# Pure: the arguments, the pipeline descriptions and the bitrate controller.
# No I/O and no dependencies, so what the tests check is all there is.
add_library(call_pure STATIC
  src/options.cpp
  src/pipeline_text.cpp
  src/bitrate.cpp)
target_include_directories(call_pure PUBLIC src)

if(PORCHLIGHT_CALL_PROGRAM)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GST REQUIRED IMPORTED_TARGET
    gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

  # The SDK installs neither a CMake package nor a .pc file of its own.
  # KVS_SDK_ROOT is either its source tree after a build (headers under
  # src/include and open-source/include, libraries under build and
  # open-source/lib) or an install prefix - Buildroot's staging directory.
  set(KVS_SDK_ROOT "" CACHE PATH "Where the KVS WebRTC C SDK was built or installed")
  find_path(KVS_WEBRTC_INCLUDE com/amazonaws/kinesis/video/webrtcclient/Include.h
    HINTS ${KVS_SDK_ROOT}/src/include ${KVS_SDK_ROOT}/include REQUIRED)
  find_path(KVS_COMMON_INCLUDE com/amazonaws/kinesis/video/common/Include.h
    HINTS ${KVS_SDK_ROOT}/open-source/include ${KVS_SDK_ROOT}/include REQUIRED)
  find_library(KVS_WEBRTC_LIB kvsWebrtcClient
    HINTS ${KVS_SDK_ROOT}/build ${KVS_SDK_ROOT}/lib REQUIRED)
  find_library(KVS_SIGNALING_LIB kvsWebrtcSignalingClient
    HINTS ${KVS_SDK_ROOT}/build ${KVS_SDK_ROOT}/lib REQUIRED)
  find_library(KVS_COMMON_LWS_LIB kvsCommonLws
    HINTS ${KVS_SDK_ROOT}/open-source/lib ${KVS_SDK_ROOT}/lib REQUIRED)

  add_executable(porchlight-call
    src/main.cpp
    src/media.cpp
    src/kvs_link.cpp)
  # SYSTEM: the SDK's C headers are not written for -Wpedantic C++, and their
  # warnings say nothing about this code.
  target_include_directories(porchlight-call SYSTEM PRIVATE ${KVS_WEBRTC_INCLUDE} ${KVS_COMMON_INCLUDE})
  # The definitions the SDK was compiled with that its public headers read.
  # A struct laid out differently here than in the library is a crash with no
  # message, so these follow the SDK's own CMakeLists rather than a guess.
  target_compile_definitions(porchlight-call PRIVATE KVS_USE_OPENSSL INCREASE_PRECISION_TIMING_LOGS)
  target_link_libraries(porchlight-call PRIVATE
    call_pure PkgConfig::GST
    ${KVS_WEBRTC_LIB} ${KVS_SIGNALING_LIB} ${KVS_COMMON_LWS_LIB})
  install(TARGETS porchlight-call RUNTIME DESTINATION bin)
  install(FILES kvs-roots.pem DESTINATION share/porchlight)
endif()

if(PORCHLIGHT_CALL_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
