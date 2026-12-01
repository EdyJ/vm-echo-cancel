add_library(vm_probe_core STATIC probe.cpp probe.h capture_writer.cpp capture_writer.h
  replay_buffer.cpp replay_buffer.h session.cpp session.h)
target_include_directories(vm_probe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vm_probe_core PUBLIC vmremote vmec_common)

add_executable(vm_probe main.cpp)
target_link_libraries(vm_probe PRIVATE vm_probe_core)
