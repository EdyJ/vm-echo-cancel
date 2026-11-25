add_executable(smoke_aec3 smoke_aec3.cpp)
target_link_libraries(smoke_aec3 PRIVATE webrtc::apm)
add_test(NAME smoke_aec3 COMMAND smoke_aec3)

add_executable(vmremote_load vmremote_load.cpp)
target_link_libraries(vmremote_load PRIVATE vmremote)
add_test(NAME vmremote_load COMMAND vmremote_load)
set_tests_properties(vmremote_load PROPERTIES SKIP_RETURN_CODE 77)
