cmake_minimum_required(VERSION 3.25)
project(vm_echo_cancel LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "vm-echo-cancel builds with MSVC for x64 only.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# /MD in every configuration: webrtc::apm is a release build and carries C++ types across its API.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)

add_compile_options(/W4 /permissive- /utf-8)

enable_testing()

include(cmake/version.cmake)
include(cmake/webrtc_apm.cmake)
include(cmake/rnnoise.cmake)

add_subdirectory(src/common)
add_subdirectory(src/aec)
add_subdirectory(src/harness)
add_subdirectory(src/vmremote)
add_subdirectory(src/probe)
add_subdirectory(src/live)
add_subdirectory(tests)

include(cmake/package.cmake)
