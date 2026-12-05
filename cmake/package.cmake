# The release package: vm-echo-cancel-<version>-win64.zip with vm_aec, vm_aec_console, the VC++
# runtime DLLs they import (app-local), vm_aec.default.ini, README.txt, LICENSE.txt and
# THIRD-PARTY-NOTICES.txt.
# Installing writes the notices from the dependencies' license files and fails if a binary imports
# a DLL that is neither installed alongside nor part of Windows (cmake/package_install.cmake).

install(TARGETS vm_aec vm_aec_console RUNTIME DESTINATION .)
install(FILES src/live/vm_aec.default.ini package/README.txt DESTINATION .)
install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)

# The redistributable VC++ runtime of the compiler in use, from its VS instance's Redist folder.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
set(_vc_runtime "")
foreach(_dll IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
  get_filename_component(_name "${_dll}" NAME)
  string(TOLOWER "${_name}" _name)
  if(_name MATCHES "^(vcruntime140|vcruntime140_1|msvcp140)\\.dll$")
    list(APPEND _vc_runtime "${_dll}")
  endif()
endforeach()
list(LENGTH _vc_runtime _count)
if(NOT _count EQUAL 3)
  message(FATAL_ERROR "VC++ runtime DLLs not found among: ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}")
endif()
install(FILES ${_vc_runtime} DESTINATION .)

get_filename_component(_linker_dir "${CMAKE_LINKER}" DIRECTORY)
find_program(DUMPBIN_EXECUTABLE dumpbin HINTS "${_linker_dir}" REQUIRED)

install(CODE "
  set(VMEC_PACKAGE_DIR \"\${CMAKE_INSTALL_PREFIX}\")
  set(VMEC_SOURCE_DIR \"${PROJECT_SOURCE_DIR}\")
  set(VMEC_APM_SOURCE_DIR \"${CMAKE_BINARY_DIR}/apm/src\")
  set(VMEC_DUMPBIN \"${DUMPBIN_EXECUTABLE}\")
  include(\"${CMAKE_CURRENT_LIST_DIR}/package_install.cmake\")
")

set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_NAME vm-echo-cancel)
set(CPACK_PACKAGE_VERSION "${VMEC_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "vm-echo-cancel-${VMEC_VERSION}-win64")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/package")
set(CPACK_VERBATIM_VARIABLES ON)
include(CPack)
