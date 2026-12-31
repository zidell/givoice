#include <jni.h>
#include <stdlib.h>
#include "givoice_audio.h"
#include "spectrum.h"

typedef struct {
    GvUploadStream *stream;
    Spectrum spectrum;
} Capture;

#define METHOD(name) Java_io_github_zidell_givoice_AudioStream_##name

JNIEXPORT jlong JNICALL METHOD(create)(JNIEnv *env, jobject self) {
    Capture *c = calloc(1, sizeof(*c));
    if (!c) return 0;
    c->stream = gv_stream_new();
    if (!c->stream) { free(c); return 0; }
    spectrum_init(&c->spectrum, 16000);
    return (jlong)(intptr_t)c;
}

JNIEXPORT jboolean JNICALL METHOD(push)(JNIEnv *env, jobject self, jlong handle,
        jshortArray samples, jint count, jdoubleArray levels) {
    Capture *c = (Capture *)(intptr_t)handle;
    jshort pcm[320];
    if (!c || count <= 0 || count > 320 || count > (*env)->GetArrayLength(env, samples) ||
            (*env)->GetArrayLength(env, levels) != 5) return JNI_FALSE;
    (*env)->GetShortArrayRegion(env, samples, 0, count, pcm);
    if (gv_stream_push(c->stream, (const uint8_t *)pcm, count * sizeof(jshort)) < 0) return JNI_FALSE;
    for (int i = 0; i < count; ++i) spectrum_sample(&c->spectrum, pcm[i] / 32768.0);
    double bands[5];
    spectrum_levels(&c->spectrum, bands);
    (*env)->SetDoubleArrayRegion(env, levels, 0, 5, bands);
    return JNI_TRUE;
}

JNIEXPORT jbyteArray JNICALL METHOD(speechMap)(JNIEnv *env, jobject self, jlong handle) {
    Capture *c = (Capture *)(intptr_t)handle;
    size_t frames = c ? (gv_stream_samples(c->stream) + 319) / 320 : 0;
    uint8_t *flags = malloc(frames);
    size_t count = c ? gv_stream_speech_map(c->stream, flags, frames) : 0;
    jbyteArray result = (*env)->NewByteArray(env, (jsize)count);
    if (result && count) (*env)->SetByteArrayRegion(env, result, 0, (jsize)count, (jbyte *)flags);
    free(flags);
    return result;
}

// Empty means no speech. A null result indicates a processing error.
JNIEXPORT jbyteArray JNICALL METHOD(finish)(JNIEnv *env, jobject self, jlong handle) {
    Capture *c = (Capture *)(intptr_t)handle;
    uint8_t *data = NULL;
    size_t size = 0;
    int status = gv_stream_finish(c->stream, &data, &size);
    jbyteArray result = NULL;
    if (status == 2) result = (*env)->NewByteArray(env, 0);
    if (status == 3 && size > 0) {
        result = (*env)->NewByteArray(env, (jsize)size);
        if (result) (*env)->SetByteArrayRegion(env, result, 0, (jsize)size, (const jbyte *)data);
    }
    gv_audio_free(data);
    return result;
}

JNIEXPORT void JNICALL METHOD(destroy)(JNIEnv *env, jobject self, jlong handle) {
    Capture *c = (Capture *)(intptr_t)handle;
    gv_stream_free(c->stream);
    free(c);
}
