package dev.purrallax.app

import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.net.Uri
import android.service.wallpaper.WallpaperService
import android.view.Surface
import android.view.SurfaceHolder
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Minimal zero-bloat Android live wallpaper engine.
 * - Video decodes via MediaCodec DIRECTLY to the WallpaperService Surface (0 JVM copies).
 * - Destroys decoder immediately on visibility=false (Zero-Driver Sleep).
 * - Queries shared Pure Blood `purrallax_core` via PurrCoreBridge (JNI).
 */
class PurrallaxWallpaperService : WallpaperService() {
    override fun onCreateEngine(): Engine = VideoEngine()

    private inner class VideoEngine : Engine() {
        private val running = AtomicBoolean(false)
        private var decodeThread: Thread? = null
        private var coreState = PurrCoreBridge.initEngine()

        private fun selectedVideoUri(): Uri? {
            val raw = getSharedPreferences("purrallax", MODE_PRIVATE)
                .getString("video_uri", null)
                ?.takeIf { it.isNotBlank() } ?: return null
            return Uri.parse(raw)
        }

        override fun onVisibilityChanged(visible: Boolean) {
            // Signal core state machine: occluded = !visible
            coreState = PurrCoreBridge.stepEngine(coreState, SIGNAL_OCCLUDED, if (visible) 0L else 1L)
            if (visible) {
                startPlaybackIfReady()
            } else {
                stopPlayback() // Release MediaCodec & GPU buffers immediately
            }
        }

        override fun onSurfaceCreated(holder: SurfaceHolder) {
            super.onSurfaceCreated(holder)
            if (isVisible) startPlaybackIfReady()
        }

        override fun onSurfaceDestroyed(holder: SurfaceHolder) {
            stopPlayback()
            super.onSurfaceDestroyed(holder)
        }

        override fun onDestroy() {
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

            decodeThread = Thread({
                decodeLoop(uri, surface)
            }, "purrallax-codec").apply { start() }
        }

        private fun stopPlayback() {
            running.set(false)
            decodeThread?.join(500)
            decodeThread = null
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
                codec.configure(format, surface, null, 0) // Zero-copy direct-to-Surface!
                codec.start()

                val info = MediaCodec.BufferInfo()
                val fpsCapStr = getSharedPreferences("purrallax", MODE_PRIVATE).getString("fps_cap", "30") ?: "30"
                val fpsCap = if (fpsCapStr == "Auto") 120 else (fpsCapStr.toIntOrNull() ?: 30)
                val minFrameNs = 1_000_000_000L / fpsCap.coerceIn(15, 240)
                var lastRenderNs = 0L
                var startNs = System.nanoTime()
                while (running.get()) {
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
            }
        }
    }

    companion object {
        const val SIGNAL_OCCLUDED = 4
    }
}
