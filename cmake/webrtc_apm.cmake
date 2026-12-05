# Builds webrtc-audio-processing (AEC3 and the rest of AudioProcessing) with Meson as a static
# /MD release library and exposes it as the imported target webrtc::apm. Abseil comes from the
# release's own Meson wrap and is bundled into the same static library.
#
# Meson runs inside vcvarsall with the generator's VS instance, Windows SDK and MSVC toolset, so
# both halves of the build use the same compiler and headers.

include(ExternalProject)
find_package(Git REQUIRED)

set(WEBRTC_APM_VERSION 2.1)
set(WEBRTC_APM_URL
  "https://freedesktop.org/software/pulseaudio/webrtc-audio-processing/webrtc-audio-processing-${WEBRTC_APM_VERSION}.tar.xz")
set(WEBRTC_APM_SHA256 ae9302824b2038d394f10213cab05312c564a038434269f11dbf68f511f9f9fe)

set(_venv_scripts "${PROJECT_SOURCE_DIR}/.venv/Scripts")
find_program(MESON_EXECUTABLE meson HINTS "${_venv_scripts}" REQUIRED)
find_program(NINJA_EXECUTABLE ninja HINTS "${_venv_scripts}" REQUIRED)

if(NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
  message(FATAL_ERROR "webrtc_apm.cmake expects a Visual Studio generator (see CMakePresets.json).")
endif()
set(_vcvarsall "${CMAKE_GENERATOR_INSTANCE}/VC/Auxiliary/Build/vcvarsall.bat")
if(NOT EXISTS "${_vcvarsall}")
  message(FATAL_ERROR "vcvarsall.bat not found: ${_vcvarsall}")
endif()
if(NOT CMAKE_CXX_COMPILER MATCHES "/MSVC/([0-9.]+)/bin/")
  message(FATAL_ERROR "Cannot derive the MSVC toolset version from ${CMAKE_CXX_COMPILER}")
endif()
set(_vctools_version "${CMAKE_MATCH_1}")

# Short directory names: Meson's object paths under bld/ reach about 130 characters, and cl.exe
# fails past MAX_PATH.
set(_apm_root "${CMAKE_BINARY_DIR}/apm")
set(_apm_install "${_apm_root}/out")
set(_apm_library "${_apm_install}/lib/libwebrtc-audio-processing-2.a")
file(TO_NATIVE_PATH "${CMAKE_CURRENT_LIST_DIR}/msvc_env.cmd" _msvc_env_cmd)

set(_in_msvc_env
  "${CMAKE_COMMAND}" -E env
    "VCVARSALL=${_vcvarsall}"
    "WINSDK_VERSION=${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}"
    "VCTOOLS_VERSION=${_vctools_version}"
    "NINJA=${NINJA_EXECUTABLE}"
  cmd /c call "${_msvc_env_cmd}")

# What the built library depends on. A build directory whose apm/ holds an install made from the
# same inputs (restored from a CI cache, for instance) uses it as it is: in a fresh build tree the
# ExternalProject steps would all run again.
set(_patch "${CMAKE_CURRENT_LIST_DIR}/patches/0001-msvc-cxx17-designated-initializers.patch")
file(SHA256 "${_patch}" _patch_hash)
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/msvc_env.cmd" _env_hash)
file(SHA256 "${PROJECT_SOURCE_DIR}/requirements.txt" _tools_hash)
file(SHA256 "${CMAKE_CURRENT_LIST_FILE}" _script_hash)
string(SHA256 _apm_key "${WEBRTC_APM_SHA256};${_patch_hash};${_env_hash};${_tools_hash};\
${_script_hash};${_vctools_version};${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION};${_apm_root}")
set(_apm_key_file "${_apm_install}/build-key.txt")
file(WRITE "${CMAKE_BINARY_DIR}/apm-build-key.txt" "${_apm_key}")
set(_apm_built_key "")
if(EXISTS "${_apm_key_file}" AND EXISTS "${_apm_library}")
  file(READ "${_apm_key_file}" _apm_built_key)
endif()

if(_apm_built_key STREQUAL _apm_key)
  message(STATUS "webrtc-audio-processing: using the existing build in ${_apm_root}")
  add_custom_target(webrtc_apm_build)
else()
# GIT_CEILING_DIRECTORIES keeps git apply from treating the extracted tree as part of this repo.
ExternalProject_Add(webrtc_apm_build
  DOWNLOAD_DIR "${_apm_root}/dl"
  SOURCE_DIR "${_apm_root}/src"
  BINARY_DIR "${_apm_root}/bld"
  INSTALL_DIR "${_apm_install}"
  STAMP_DIR "${_apm_root}/stamp"
  TMP_DIR "${_apm_root}/tmp"
  URL "${WEBRTC_APM_URL}"
  URL_HASH SHA256=${WEBRTC_APM_SHA256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  PATCH_COMMAND
    "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${_apm_root}"
    "${GIT_EXECUTABLE}" apply -p1 "${_patch}"
  CONFIGURE_COMMAND
    ${_in_msvc_env} "${MESON_EXECUTABLE}" setup --reconfigure <BINARY_DIR> <SOURCE_DIR>
      --backend=ninja
      --buildtype=release
      -Ddefault_library=static
      -Db_vscrt=md
      --prefix=<INSTALL_DIR>
      --libdir=lib
  BUILD_COMMAND ${_in_msvc_env} "${MESON_EXECUTABLE}" compile -C <BINARY_DIR>
  INSTALL_COMMAND ${_in_msvc_env} "${MESON_EXECUTABLE}" install -C <BINARY_DIR> --no-rebuild --quiet
  BUILD_BYPRODUCTS "${_apm_library}"
  USES_TERMINAL_CONFIGURE TRUE
  USES_TERMINAL_BUILD TRUE)
ExternalProject_Add_Step(webrtc_apm_build build_key
  COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/apm-build-key.txt" "${_apm_key_file}"
  DEPENDEES install)
endif()

# Interface include directories must exist at configure time.
file(MAKE_DIRECTORY "${_apm_install}/include/webrtc-audio-processing-2")

add_library(webrtc::apm STATIC IMPORTED GLOBAL)
set_target_properties(webrtc::apm PROPERTIES
  IMPORTED_LOCATION "${_apm_library}"
  INTERFACE_INCLUDE_DIRECTORIES
    "${_apm_install}/include/webrtc-audio-processing-2;${_apm_install}/include"
  INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    "${_apm_install}/include/webrtc-audio-processing-2;${_apm_install}/include"
  INTERFACE_COMPILE_DEFINITIONS "WEBRTC_WIN;NOMINMAX;_USE_MATH_DEFINES;__STDC_FORMAT_MACROS=1"
  INTERFACE_LINK_LIBRARIES winmm)
add_dependencies(webrtc::apm webrtc_apm_build)

# Internal headers from the extracted source tree, for code that constructs AEC3 classes directly.
# Consumers compile with the Meson build's defines and language mode so that class layouts match
# the library; keep them to the few files that need it.
set(_apm_internal_includes
  "${_apm_root}/src/webrtc"
  "${_apm_root}/src/subprojects/abseil-cpp-20240722.0")
foreach(_dir IN LISTS _apm_internal_includes)
  file(MAKE_DIRECTORY "${_dir}")
endforeach()

add_library(webrtc::apm_internal INTERFACE IMPORTED GLOBAL)
set_target_properties(webrtc::apm_internal PROPERTIES
  INTERFACE_INCLUDE_DIRECTORIES "${_apm_internal_includes}"
  INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_apm_internal_includes}"
  INTERFACE_COMPILE_DEFINITIONS "NDEBUG;_WINSOCKAPI_;WEBRTC_ENABLE_AVX2;WEBRTC_APM_DEBUG_DUMP=0"
  INTERFACE_COMPILE_OPTIONS "/Zc:__cplusplus"
  INTERFACE_LINK_LIBRARIES webrtc::apm)
