add_library(vm_aec_core STATIC auto_delay.cpp auto_delay.h config.cpp config.h connection.cpp
  connection.h delay_tracker.cpp delay_tracker.h event_log.cpp event_log.h live_aec.cpp live_aec.h
  replay_save.cpp replay_save.h runtime.cpp runtime.h runtime_status.h timing.h
  tray_status.cpp tray_status.h watchdog_policy.h worker.cpp worker.h)
target_include_directories(vm_aec_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vm_aec_core PUBLIC vm_probe_core vmec_aec vmec_common shell32 ole32)

add_executable(vm_aec main.cpp)
target_link_libraries(vm_aec PRIVATE vm_aec_core)
