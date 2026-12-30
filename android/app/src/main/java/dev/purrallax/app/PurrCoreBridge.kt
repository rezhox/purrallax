package dev.purrallax.app

/**
 * Minimal JNI bridge to the shared Pure Blood `libpurrallax_core.so`.
 * Keeps Android free of duplicate state-machine / governor / parallax math.
 */
object PurrCoreBridge {
    init {
        System.loadLibrary("purrallax_jni")
    }

    external fun initEngine(): Long
    external fun stepEngine(handle: Long, signalCode: Int, arg: Long): Long
    external fun releaseEngine(handle: Long)
}
