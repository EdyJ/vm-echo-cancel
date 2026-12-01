add_library(vm_aec_core STATIC auto_delay.cpp auto_delay.h delay_tracker.cpp delay_tracker.h
  live_aec.cpp live_aec.h)
target_include_directories(vm_aec_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vm_aec_core PUBLIC vm_probe_core vmec_aec vmec_common)

add_executable(vm_aec main.cpp)
target_link_libraries(vm_aec PRIVATE vm_aec_core)
