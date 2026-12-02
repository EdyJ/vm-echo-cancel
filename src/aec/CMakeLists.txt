# The only target that compiles against AEC3's internal headers (see webrtc::apm_internal).
add_library(vmec_aec3_factory STATIC aec3_factory.cpp aec3_factory.h)
target_include_directories(vmec_aec3_factory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vmec_aec3_factory PUBLIC webrtc::apm PRIVATE webrtc::apm_internal)

add_library(vmec_aec STATIC aec_processor.cpp aec_processor.h noise_suppressor.cpp
  noise_suppressor.h resync_detector.cpp resync_detector.h)
target_include_directories(vmec_aec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vmec_aec PUBLIC vmec_aec3_factory vmec_common webrtc::apm
  PRIVATE rnnoise::rnnoise)
