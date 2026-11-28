add_library(aec_harness_core STATIC
  analysis.cpp analysis.h
  clips.cpp clips.h
  dsp.cpp dsp.h
  json.cpp json.h
  settings_keys.cpp settings_keys.h
  stoi.cpp stoi.h)
target_include_directories(aec_harness_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(aec_harness_core PUBLIC vmec_aec vmec_common)

add_executable(aec_harness main.cpp)
target_link_libraries(aec_harness PRIVATE aec_harness_core)
