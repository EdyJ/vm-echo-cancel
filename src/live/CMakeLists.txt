add_library(vm_aec_core STATIC auto_delay.cpp auto_delay.h autostart.cpp autostart.h config.cpp
  config.h connection.cpp connection.h delay_tracker.cpp delay_tracker.h event_log.cpp event_log.h
  instance.h live_aec.cpp live_aec.h replay_save.cpp replay_save.h runtime.cpp runtime.h
  runtime_status.h timing.h tray_icon.cpp tray_icon.h tray_status.cpp tray_status.h
  watchdog_policy.h worker.cpp worker.h)
target_include_directories(vm_aec_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(vm_aec_core PUBLIC vm_probe_core vmec_aec vmec_common shell32 ole32 advapi32)

# kDefaultConfigText is vm_aec.default.ini, the file the release package ships.
file(READ vm_aec.default.ini VMEC_DEFAULT_CONFIG)
configure_file(default_config.inc.in default_config.inc @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS vm_aec.default.ini)
configure_file(version.h.in version.h @ONLY)

# vm_aec runs from the notification area; vm_aec_console is the same from the console.
set(VMEC_EXE vm_aec)
set(VMEC_FILE_DESCRIPTION "vm-echo-cancel: echo cancellation for VoiceMeeter")
configure_file(version.rc.in vm_aec.rc @ONLY)
add_executable(vm_aec WIN32 tray_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/vm_aec.rc)
target_link_libraries(vm_aec PRIVATE vm_aec_core user32 gdi32)

set(VMEC_EXE vm_aec_console)
set(VMEC_FILE_DESCRIPTION "vm-echo-cancel: echo cancellation for VoiceMeeter, console")
configure_file(version.rc.in vm_aec_console.rc @ONLY)
add_executable(vm_aec_console console_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/vm_aec_console.rc)
target_link_libraries(vm_aec_console PRIVATE vm_aec_core)
