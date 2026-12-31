# Keep JNI bridge & manifest-referenced entry points
-keep class dev.purrallax.app.PurrCoreBridge { *; }
-keep class dev.purrallax.app.PurrallaxWallpaperService { *; }
-keep class dev.purrallax.app.MainActivity { *; }
-keepclassmembers class * {
    native <methods>;
}
