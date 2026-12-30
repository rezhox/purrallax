#include <jni.h>
#include <stdint.h>
#include <stdlib.h>

// Matches generated include/purrallax_core.h (@repr(C) PurrEngineC)
typedef struct {
    int32_t kind;
    int32_t worker;
    int32_t decode_tier;
    int32_t fullscreen;
    int32_t occluded;
    int32_t locked;
    int32_t battery_saver;
    uint64_t outputs;
    int32_t idle;
} PurrEngineC;

extern int32_t purr_core_engine_init(PurrEngineC *out);
extern int32_t purr_core_engine_step(PurrEngineC *state, int32_t signal_code, uint64_t arg);
extern int32_t blood_thread_enter(void);
extern void blood_thread_leave(void);

JNIEXPORT jlong JNICALL
Java_dev_purrallax_app_PurrCoreBridge_initEngine(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    blood_thread_enter();
    PurrEngineC *st = (PurrEngineC *)calloc(1, sizeof(PurrEngineC));
    if (!st) return 0;
    purr_core_engine_init(st);
    return (jlong)(uintptr_t)st;
}

JNIEXPORT jlong JNICALL
Java_dev_purrallax_app_PurrCoreBridge_stepEngine(JNIEnv *env, jobject thiz, jlong handle, jint signal_code, jlong arg) {
    (void)env; (void)thiz;
    PurrEngineC *st = (PurrEngineC *)(uintptr_t)handle;
    if (!st) return handle;
    blood_thread_enter();
    (void)purr_core_engine_step(st, (int32_t)signal_code, (uint64_t)arg);
    return handle;
}

JNIEXPORT void JNICALL
Java_dev_purrallax_app_PurrCoreBridge_releaseEngine(JNIEnv *env, jobject thiz, jlong handle) {
    (void)env; (void)thiz;
    PurrEngineC *st = (PurrEngineC *)(uintptr_t)handle;
    free(st);
    blood_thread_leave();
}
