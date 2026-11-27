/* Givoice's portable, scalar floating-point build of upstream Opus 1.6.1.
 * Keep identical on Linux, macOS and Windows; no architecture-specific objects,
 * CPU dispatch, DNN weights or platform-dependent runtime libraries. */
#ifndef GIVOICE_OPUS_CONFIG_H
#define GIVOICE_OPUS_CONFIG_H
#define OPUS_BUILD 1
#define USE_ALLOCA 1
#define HAVE_LRINT 1
#define HAVE_LRINTF 1
#define PACKAGE_VERSION "1.6.1"
/* The disabled custom-mode API leaves these three symbols without OPUS_EXPORT.
 * Namespace them as well, including on platforms without ELF visibility. */
#define opus_custom_encoder_ctl gv_opus_custom_encoder_ctl
#define opus_custom_decoder_ctl gv_opus_custom_decoder_ctl
#define opus_custom_mode_create gv_opus_custom_mode_create
#if defined(__GNUC__) && !defined(_WIN32)
/* PulseAudio or other system frameworks may load their own libopus. Keep the
 * bundled implementation private so their opaque codec states cannot mix. */
#define OPUS_EXPORT __attribute__((visibility("hidden")))
#endif
#ifndef _WIN32
#define HAVE_ALLOCA_H 1
#endif
#endif
