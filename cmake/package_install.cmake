# Install step of the release package (cmake/package.cmake), with these set:
#   VMEC_PACKAGE_DIR     the installed package folder
#   VMEC_SOURCE_DIR      the repository
#   VMEC_APM_SOURCE_DIR  the extracted webrtc-audio-processing release
#   VMEC_DUMPBIN         dumpbin.exe
# Writes THIRD-PARTY-NOTICES.txt, then checks every installed .exe and .dll: each DLL it imports
# must be installed alongside or be part of Windows.

# Name|version|upstream|license|file[|file...]: the license files in the order they are reproduced.
set(_notices
  "webrtc-audio-processing|2.1|https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing|BSD-3-Clause|${VMEC_APM_SOURCE_DIR}/COPYING"
  "WebRTC (in webrtc-audio-processing)||https://webrtc.org|BSD-3-Clause, with an additional patent grant|${VMEC_APM_SOURCE_DIR}/webrtc/LICENSE|${VMEC_APM_SOURCE_DIR}/webrtc/PATENTS"
  "PFFFT (in webrtc-audio-processing)||https://bitbucket.org/jpommier/pffft|FFTPACK license (BSD-style)|${VMEC_APM_SOURCE_DIR}/webrtc/third_party/pffft/LICENSE"
  "RNNoise (in webrtc-audio-processing)||https://github.com/xiph/rnnoise|BSD-3-Clause|${VMEC_APM_SOURCE_DIR}/webrtc/third_party/rnnoise/COPYING"
  "Abseil|20240722.0|https://github.com/abseil/abseil-cpp|Apache-2.0|${VMEC_APM_SOURCE_DIR}/subprojects/abseil-cpp-20240722.0/LICENSE"
  "RNNoise|0.2|https://github.com/xiph/rnnoise|BSD-3-Clause|${VMEC_SOURCE_DIR}/third_party/rnnoise/LICENSE"
  "Voicemeeter Remote API (Voicemeeter-SDK)||https://github.com/vburel2018/Voicemeeter-SDK|MIT|${VMEC_SOURCE_DIR}/third_party/voicemeeter/LICENSE")

set(_rule "================================================================================")
set(_text "vm-echo-cancel includes the following third-party software.\n")
foreach(_entry IN LISTS _notices)
  string(REPLACE "|" ";" _fields "${_entry}")
  list(LENGTH _fields _count)
  if(_count LESS 5)
    message(FATAL_ERROR "notice without a license file: ${_entry}")
  endif()
  list(POP_FRONT _fields _name _version _url _license)
  set(_title "${_name}")
  if(NOT _version STREQUAL "")
    string(APPEND _title " ${_version}")
  endif()
  string(APPEND _text "\n${_rule}\n${_title}\n${_url}\nLicense: ${_license}\n${_rule}\n")
  foreach(_file IN LISTS _fields)
    if(NOT EXISTS "${_file}")
      message(FATAL_ERROR "license file missing: ${_file}")
    endif()
    file(READ "${_file}" _license_text)
    string(REPLACE "\r\n" "\n" _license_text "${_license_text}")
    string(APPEND _text "\n${_license_text}")
  endforeach()
endforeach()
file(WRITE "${VMEC_PACKAGE_DIR}/THIRD-PARTY-NOTICES.txt" "${_text}")
message(STATUS "Written: ${VMEC_PACKAGE_DIR}/THIRD-PARTY-NOTICES.txt")

# DLLs of Windows itself; api-ms-win-* (the Universal CRT and API sets) is part of Windows 10 and
# later.
set(_windows_dlls advapi32 bcrypt comctl32 comdlg32 crypt32 gdi32 kernel32 ntdll ole32 oleaut32
  shell32 shlwapi user32 uxtheme version winmm ws2_32)

file(GLOB _binaries "${VMEC_PACKAGE_DIR}/*.exe" "${VMEC_PACKAGE_DIR}/*.dll")
set(_shipped "")
foreach(_binary IN LISTS _binaries)
  get_filename_component(_name "${_binary}" NAME_WE)
  string(TOLOWER "${_name}" _name)
  list(APPEND _shipped "${_name}")
endforeach()

set(_missing "")
foreach(_binary IN LISTS _binaries)
  execute_process(COMMAND "${VMEC_DUMPBIN}" /nologo /dependents "${_binary}"
    OUTPUT_VARIABLE _dump RESULT_VARIABLE _result)
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "dumpbin failed on ${_binary}")
  endif()
  # The dependency lists hold one indented file name per line; the header names the binary's path.
  string(REGEX REPLACE "\r?\n" ";" _lines "${_dump}")
  set(_imports "")
  foreach(_dump_line IN LISTS _lines)
    if(_dump_line MATCHES "^[ \t]+([^ \t\\\\/:]+\\.[dD][lL][lL])[ \t]*$")
      list(APPEND _imports "${CMAKE_MATCH_1}")
    endif()
  endforeach()
  get_filename_component(_binary_name "${_binary}" NAME)
  set(_line "")
  foreach(_import IN LISTS _imports)
    string(TOLOWER "${_import}" _dll)
    string(REGEX REPLACE "\\.dll$" "" _dll "${_dll}")
    if(_dll IN_LIST _shipped)
      set(_where "shipped")
    elseif(_dll IN_LIST _windows_dlls OR _dll MATCHES "^api-ms-win-")
      set(_where "Windows")
    else()
      set(_where "MISSING")
      list(APPEND _missing "${_binary_name}: ${_import}")
    endif()
    string(APPEND _line " ${_import} (${_where})")
  endforeach()
  message(STATUS "${_binary_name} imports:${_line}")
endforeach()
if(_missing)
  list(JOIN _missing "\n  " _missing)
  message(FATAL_ERROR "DLLs neither shipped nor part of Windows:\n  ${_missing}")
endif()
