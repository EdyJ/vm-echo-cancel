add_executable(smoke_aec3 smoke_aec3.cpp)
target_link_libraries(smoke_aec3 PRIVATE webrtc::apm)
add_test(NAME smoke_aec3 COMMAND smoke_aec3)

add_executable(aec3_factory_parity aec3_factory_parity.cpp)
target_link_libraries(aec3_factory_parity PRIVATE vmec_aec3_factory)
add_test(NAME aec3_factory_parity COMMAND aec3_factory_parity)

add_executable(aec_processor aec_processor_test.cpp)
target_link_libraries(aec_processor PRIVATE vmec_aec)
add_test(NAME aec_processor COMMAND aec_processor)

add_executable(noise_suppressor noise_suppressor_test.cpp)
target_link_libraries(noise_suppressor PRIVATE vmec_aec)
add_test(NAME noise_suppressor COMMAND noise_suppressor)

add_executable(spsc_ring spsc_ring_test.cpp)
target_link_libraries(spsc_ring PRIVATE vmec_common)
add_test(NAME spsc_ring COMMAND spsc_ring)

add_executable(wav_writer wav_writer_test.cpp)
target_link_libraries(wav_writer PRIVATE vmec_common)
add_test(NAME wav_writer COMMAND wav_writer)

add_executable(wav_reader wav_reader_test.cpp)
target_link_libraries(wav_reader PRIVATE vmec_common)
add_test(NAME wav_reader COMMAND wav_reader)

add_executable(probe_capture probe_capture_test.cpp)
target_link_libraries(probe_capture PRIVATE vm_probe_core)
add_test(NAME probe_capture COMMAND probe_capture)

add_executable(vmremote_load vmremote_load.cpp)
target_link_libraries(vmremote_load PRIVATE vmremote)
add_test(NAME vmremote_load COMMAND vmremote_load)
set_tests_properties(vmremote_load PROPERTIES SKIP_RETURN_CODE 77)

add_executable(harness_core harness_core_test.cpp)
target_link_libraries(harness_core PRIVATE aec_harness_core)
add_test(NAME harness_core COMMAND harness_core)

add_executable(delay_tracker delay_tracker_test.cpp)
target_link_libraries(delay_tracker PRIVATE vm_aec_core)
target_compile_definitions(delay_tracker PRIVATE VMEC_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME delay_tracker COMMAND delay_tracker)

add_executable(live_callback live_callback_test.cpp)
target_link_libraries(live_callback PRIVATE vm_aec_core)
add_test(NAME live_callback COMMAND live_callback)

add_executable(auto_delay auto_delay_test.cpp)
target_link_libraries(auto_delay PRIVATE vm_aec_core)
add_test(NAME auto_delay COMMAND auto_delay)

add_executable(config config_test.cpp)
target_link_libraries(config PRIVATE vm_aec_core)
add_test(NAME config COMMAND config)

add_executable(auto_delay_replay auto_delay_replay_test.cpp)
target_link_libraries(auto_delay_replay PRIVATE vm_aec_core)
target_compile_definitions(auto_delay_replay PRIVATE VMEC_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME auto_delay_replay COMMAND auto_delay_replay)
set_tests_properties(auto_delay_replay PROPERTIES SKIP_RETURN_CODE 77)

add_executable(resync_detector resync_detector_test.cpp)
target_link_libraries(resync_detector PRIVATE vmec_aec)
add_test(NAME resync_detector COMMAND resync_detector)

add_executable(event_log event_log_test.cpp)
target_link_libraries(event_log PRIVATE vm_aec_core)
add_test(NAME event_log COMMAND event_log)

add_executable(connection connection_test.cpp)
target_link_libraries(connection PRIVATE vm_aec_core)
add_test(NAME connection COMMAND connection)

add_executable(watchdog_policy watchdog_policy_test.cpp)
target_link_libraries(watchdog_policy PRIVATE vm_aec_core)
add_test(NAME watchdog_policy COMMAND watchdog_policy)

add_executable(worker worker_test.cpp)
target_link_libraries(worker PRIVATE vm_aec_core)
add_test(NAME worker COMMAND worker)

add_executable(replay replay_test.cpp)
target_link_libraries(replay PRIVATE vm_aec_core aec_harness_core)
target_compile_definitions(replay PRIVATE AEC_HARNESS_EXE="$<TARGET_FILE:aec_harness>")
add_dependencies(replay aec_harness)
add_test(NAME replay COMMAND replay)

add_executable(tray_status tray_status_test.cpp)
target_link_libraries(tray_status PRIVATE vm_aec_core)
add_test(NAME tray_status COMMAND tray_status)

add_executable(tray_app tray_app_test.cpp)
target_link_libraries(tray_app PRIVATE vm_aec_core)
add_test(NAME tray_app COMMAND tray_app)
