package dev.purrallax.app

import android.content.SharedPreferences
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.net.Uri
import android.os.PowerManager
import android.service.wallpaper.WallpaperService
import android.view.Surface
import android.view.SurfaceHolder
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Lightweight Android live wallpaper engine.
 * - Decodes video via MediaCodec directly to the WallpaperService Surface (0 JVM copies).
 * - Releases decoder immediately when hidden or (optionally) in Battery Saver mode.
 * - Hot-swaps media and fps_cap on SharedPreferences change.
 * - Queries shared Blood `purrallax_core` via PurrCoreBridge (JNI).
 */
class PurrallaxWallpaperService : WallpaperService() {
    override fun onCreateEngine(): Engine = VideoEngine()

    private inner class VideoEngine : Engine(), SharedPreferences.OnSharedPreferenceChangeListener {
        private val running = AtomicBoolean(false)
        private var decodeThread: Thread? = null
        private var coreState = PurrCoreBridge.initEngine()
        private var currentUri: String? = null
        private val prefs by lazy { getSharedPreferences("purrallax", MODE_PRIVATE) }
        private val powerManager by lazy { getSystemService(POWER_SERVICE) as PowerManager }

        private fun selectedVideoUri(): Uri? {
            val raw = prefs.getString("applied_uri", null)?.takeIf { it.isNotBlank() }
                ?: prefs.getString("video_uri", null)?.takeIf { it.isNotBlank() }
                ?: return null
            return Uri.parse(raw)
        }

        private fun shouldPauseForBattery(): Boolean {
            return prefs.getBoolean("pause_battery", true) && powerManager.isPowerSaveMode
        }

        override fun onCreate(surfaceHolder: SurfaceHolder) {
            super.onCreate(surfaceHolder)
            prefs.registerOnSharedPreferenceChangeListener(this)
        }

        override fun onSharedPreferenceChanged(sp: SharedPreferences?, key: String?) {
            if (key == "applied_uri" || key == "video_uri") {
                val next = selectedVideoUri()?.toString()
                if (next != currentUri) {
                    stopPlayback()
                    if (isVisible && !shouldPauseForBattery()) {
                        startPlaybackIfReady()
                    }
                }
            } else if (key == "pause_battery") {
                if (shouldPauseForBattery()) {
                    stopPlayback()
                } else if (isVisible) {
                    startPlaybackIfReady()
                }
            }
        }

        override fun onVisibilityChanged(visible: Boolean) {
            coreState = PurrCoreBridge.stepEngine(coreState, SIGNAL_OCCLUDED, if (visible) 0L else 1L)
            if (visible && !shouldPauseForBattery()) {
                startPlaybackIfReady()
            } else {
                stopPlayback()
            }
        }

        override fun onSurfaceCreated(holder: SurfaceHolder) {
            super.onSurfaceCreated(holder)
            if (isVisible && !shouldPauseForBattery()) startPlaybackIfReady()
        }

        override fun onSurfaceDestroyed(holder: SurfaceHolder) {
            stopPlayback()
            super.onSurfaceDestroyed(holder)
        }

        override fun onDestroy() {
            prefs.unregisterOnSharedPreferenceChangeListener(this)
            stopPlayback()
            if (coreState != 0L) {
                PurrCoreBridge.releaseEngine(coreState)
                coreState = 0L
            }
            super.onDestroy()
        }

        private fun startPlaybackIfReady() {
            val uri = selectedVideoUri() ?: return
            val surface = surfaceHolder?.surface ?: return
            if (!surface.isValid || running.getAndSet(true)) return
            currentUri = uri.toString()

            decodeThread = Thread({
                decodeLoop(uri, surface)
            }, "purrallax-codec").apply { start() }
        }

        private fun stopPlayback() {
            running.set(false)
            decodeThread?.join(600)
            decodeThread = null
            currentUri = null
        }

        private fun decodeLoop(uri: Uri, surface: Surface) {
            val extractor = MediaExtractor()
            var codec: MediaCodec? = null
            try {
                extractor.setDataSource(this@PurrallaxWallpaperService, uri, null)
                var videoTrack = -1
                var format: MediaFormat? = null
                for (i in 0 until extractor.trackCount) {
                    val f = extractor.getTrackFormat(i)
                    val mime = f.getString(MediaFormat.KEY_MIME) ?: continue
                    if (mime.startsWith("video/")) {
                        videoTrack = i
                        format = f
                        break
                    }
                }
                if (videoTrack < 0 || format == null) return
                extractor.selectTrack(videoTrack)

                val mime = format.getString(MediaFormat.KEY_MIME) ?: return
                codec = MediaCodec.createDecoderByType(mime)
                codec.configure(format, surface, null, 0)
                codec.start()

                val info = MediaCodec.BufferInfo()
                var lastRenderNs = 0L
                var startNs = System.nanoTime()
                while (running.get()) {
                    if (shouldPauseForBattery()) break
                    val fpsCapStr = prefs.getString("fps_cap", "30") ?: "30"
                    val fpsCap = if (fpsCapStr == "Auto") 120 else (fpsCapStr.toIntOrNull() ?: 30)
                    val minFrameNs = 1_000_000_000L / fpsCap.coerceIn(15, 240)

                    val inIdx = codec.dequeueInputBuffer(10_000)
                    if (inIdx >= 0) {
                        val buf = codec.getInputBuffer(inIdx) ?: continue
                        val sampleSize = extractor.readSampleData(buf, 0)
                        if (sampleSize < 0) {
                            extractor.seekTo(0, MediaExtractor.SEEK_TO_PREVIOUS_SYNC)
                            startNs = System.nanoTime()
                            codec.queueInputBuffer(inIdx, 0, 0, 0, 0)
                        } else {
                            codec.queueInputBuffer(inIdx, 0, sampleSize, extractor.sampleTime, 0)
                            extractor.advance()
                        }
                    }

                    val outIdx = codec.dequeueOutputBuffer(info, 10_000)
                    if (outIdx >= 0) {
                        val targetNs = startNs + info.presentationTimeUs * 1_000L
                        val sleepMs = (targetNs - System.nanoTime()) / 1_000_000L
                        if (sleepMs > 1) Thread.sleep(sleepMs)
                        val nowNs = System.nanoTime()
                        val render = (lastRenderNs == 0L) || (nowNs - lastRenderNs >= minFrameNs - 1_500_000L)
                        codec.releaseOutputBuffer(outIdx, render)
                        if (render) lastRenderNs = nowNs
                    }
                }
            } finally {
                try { codec?.stop() } catch (_: Throwable) {}
                try { codec?.release() } catch (_: Throwable) {}
                extractor.release()
                running.set(false)
            }
        }
    }

    companion object {
        const val SIGNAL_OCCLUDED = 4
    }
}
