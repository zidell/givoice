# Bundled Opus

Upstream: https://opus-codec.org/downloads/ — libopus 1.6.1, January 14, 2026.
Archive: https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
Published SHA256 (verified before extraction):
`6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1`

The upstream C files and headers are unmodified. `sources.txt` selects the
portable `OPUS_SOURCES`, `OPUS_SOURCES_FLOAT`, `CELT_SOURCES`, `SILK_SOURCES` and
`SILK_SOURCES_FLOAT` lists in the retained upstream `*_sources.mk` files.
Only those C sources and their generic headers are retained; no SIMD/assembly,
tests, DNN weights, build-time downloads or runtime shared library are needed.
`config.h` is Givoice's portable scalar floating-point configuration, shared by
the shell, SwiftPM and Cargo builds. COPYING and AUTHORS retain upstream notices.
Bundled public Opus symbols are hidden on Unix to avoid interposing a system
libopus loaded by PulseAudio or another framework. The three remaining
custom-mode entry points are prefixed with `gv_` on all platforms.
The combined `../../THIRD_PARTY_NOTICES.txt` ships with all three apps.
