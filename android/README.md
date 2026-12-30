# Purrallax Android

Native `WallpaperService` using `MediaExtractor` + `MediaCodec` decoded directly onto the engine `Surface`, backed by `libpurrallax_core.so` (`arm64-v8a`) through JNI (`purrallax_jni.c`).

Releases `MediaCodec` in `onVisibilityChanged(false)` and `onSurfaceDestroyed()`.

## Build APK

```bash
blood build core_abi --release --target android-arm64 --emit cdylib -o android/app/src/main/jniLibs/arm64-v8a/libpurrallax_core.so
cd android && gradle assembleRelease
```
