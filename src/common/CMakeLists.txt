add_library(vmec_common STATIC dsp.cpp dsp.h ini.cpp ini.h spsc_ring.h wav_reader.cpp
  wav_reader.h wav_writer.cpp wav_writer.h)
target_include_directories(vmec_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
