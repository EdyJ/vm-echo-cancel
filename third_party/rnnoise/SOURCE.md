# RNNoise license

- Upstream: https://github.com/xiph/rnnoise, release 0.2
- Files: `LICENSE`, a byte-exact copy of the release tarball's `COPYING`.

The library itself is not vendored: `cmake/rnnoise.cmake` fetches the release tarball and links it statically into `vm_aec`, `vm_aec_console` and `aec_harness`. The license is BSD-3-Clause; binary distributions must reproduce `LICENSE`.
