cmake_minimum_required(VERSION 3.22)
project(givoice_audio C)
set(audio "${CMAKE_CURRENT_SOURCE_DIR}/../shared/audio")
set(opus "${audio}/vendor/opus")
file(STRINGS "${opus}/sources.txt" sources)
list(TRANSFORM sources PREPEND "${opus}/")
add_library(givoice_audio SHARED src/main/c/audio.c
    "${audio}/audio_trim.c" "${audio}/audio_upload.c" "${audio}/silero_vad.c"
    "${audio}/vendor/silero_vad/weights.c" ${sources})
target_include_directories(givoice_audio PRIVATE "${audio}/include" ../linux/src
    "${opus}" "${opus}/include" "${opus}/celt" "${opus}/silk" "${opus}/silk/float")
target_compile_definitions(givoice_audio PRIVATE HAVE_CONFIG_H)
target_compile_options(givoice_audio PRIVATE -O2 -fvisibility=hidden)
target_link_libraries(givoice_audio PRIVATE m)
