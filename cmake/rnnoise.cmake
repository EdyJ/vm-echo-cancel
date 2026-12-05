# Fetches RNNoise as a SHA256-pinned release tarball (it includes the default model) and builds
# its library sources as the static target rnnoise::rnnoise.
#
# MSVC defines neither __SSE__ nor __SSE2__; the OPUS_X86_MAY_HAVE_* defines make RNNoise's
# x86_arch_macros.h set them, selecting its SSE2 vector code, which every x64 CPU runs. Runtime
# dispatch to SSE4.1/AVX2 (RNN_ENABLE_X86_RTCD) is not built.

include(FetchContent)

set(RNNOISE_VERSION 0.2)
FetchContent_Declare(rnnoise
  URL "https://github.com/xiph/rnnoise/releases/download/v${RNNOISE_VERSION}/rnnoise-${RNNOISE_VERSION}.tar.gz"
  URL_HASH SHA256=90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(rnnoise)

enable_language(C)
set(_rnnoise_src "${rnnoise_SOURCE_DIR}/src")
add_library(rnnoise STATIC
  "${_rnnoise_src}/denoise.c"
  "${_rnnoise_src}/rnn.c"
  "${_rnnoise_src}/pitch.c"
  "${_rnnoise_src}/kiss_fft.c"
  "${_rnnoise_src}/celt_lpc.c"
  "${_rnnoise_src}/nnet.c"
  "${_rnnoise_src}/nnet_default.c"
  "${_rnnoise_src}/parse_lpcnet_weights.c"
  "${_rnnoise_src}/rnnoise_data.c"
  "${_rnnoise_src}/rnnoise_tables.c")
set_target_properties(rnnoise PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
# Third-party code: its own warning level instead of the project's /W4 /permissive-.
set_property(TARGET rnnoise PROPERTY COMPILE_OPTIONS /W1 /utf-8)
target_compile_definitions(rnnoise PRIVATE
  OPUS_X86_MAY_HAVE_SSE OPUS_X86_MAY_HAVE_SSE2 _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
target_include_directories(rnnoise
  PUBLIC "${rnnoise_SOURCE_DIR}/include"
  PRIVATE "${_rnnoise_src}")
add_library(rnnoise::rnnoise ALIAS rnnoise)
