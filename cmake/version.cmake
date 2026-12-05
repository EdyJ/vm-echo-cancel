# VMEC_VERSION: the environment variable of that name (CI on a tag: the tag without its v), else
# `git describe` of the nearest v* tag without its v, else 0.0.0-dev. Taken at configure time.
# VMEC_VERSION_NUMBERS: its leading major.minor.patch as "major,minor,patch,0", for the version
# resource.

if(DEFINED ENV{VMEC_VERSION} AND NOT "$ENV{VMEC_VERSION}" STREQUAL "")
  set(VMEC_VERSION "$ENV{VMEC_VERSION}")
else()
  find_package(Git QUIET)
  set(_describe "")
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" describe --tags --match "v[0-9]*" --dirty
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
      OUTPUT_VARIABLE _describe
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
  endif()
  if(_describe MATCHES "^v(.+)$")
    set(VMEC_VERSION "${CMAKE_MATCH_1}")
  else()
    set(VMEC_VERSION "0.0.0-dev")
  endif()
endif()

if(NOT VMEC_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
  message(FATAL_ERROR "VMEC_VERSION ${VMEC_VERSION} does not start with major.minor.patch")
endif()
set(VMEC_VERSION_NUMBERS "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")
message(STATUS "vm-echo-cancel version ${VMEC_VERSION}")
