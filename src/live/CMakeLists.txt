add_library(vm_aec_core STATIC auto_delay.cpp auto_delay.h autostart.cpp autostart.h config.cpp
  config.h connection.cpp connection.h delay_tracker.cpp delay_tracker.h event_log.cpp event_log.h
  instance.h live_aec.cpp live_aec.h replay_save.cpp replay_save.h runtime.cpp runtime.h
  runtime_status.h timing.h tray_icon.cpp tray_icon.h tray_status.cpp tray_status.h
  watchdog_policy.h worker.cpp worker.h)
target_include_directories(vm_aec_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vm_aec_core PUBLIC vm_probe_core vmec_aec vmec_common shell32 ole32 advapi32)

# vm_aec runs from the notification area; vm_aec_console is the same from the console.
add_executable(vm_aec WIN32 tray_main.cpp)
target_link_libraries(vm_aec PRIVATE vm_aec_core user32 gdi32)

add_executable(vm_aec_console console_main.cpp)
target_link_libraries(vm_aec_console PRIVATE vm_aec_core)
