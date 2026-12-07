# SpeexDSP echo cancellation subset

Source: https://github.com/xiph/speexdsp
Commit: `7a158783df74efe7c2d1c6ee8363c1e695c71226`

Only echo cancellation and the fixed-point KISS FFT backend are compiled.
Upstream source and copyright notices are retained; generated integer types
and compile options live in cmake/speexdsp-minimal. No SIMD, resampler,
file I/O or server threads are included. BSD-style license: COPYING.
