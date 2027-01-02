package dev.purrallax.app

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.SharedPreferences
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.net.Uri
import android.os.BatteryManager
import android.os.Build
import android.os.PowerManager
import android.service.wallpaper.WallpaperService
import android.util.Log
import android.view.Surface
import android.view.SurfaceHolder
import java.io.File
import java.io.FileInputStream
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Lightweight Android live wallpaper engine.
 * - Decodes video via MediaCodec directly to the WallpaperService Surface (0 JVM copies).
 * - In Battery Saver (while unplugged), renders a static frame once so the screen is never black,
 *   then releases the decoder immediately.
 * - Listens to power-save and charging broadcasts so playback resumes immediately on charge
 *   or when Battery Saver turns off — no user interaction required.
 * - Hot-swaps media and fps_cap on SharedPreferences change.
 * - Queries shared Blood `purrallax_core` via PurrCoreBridge (JNI).
 */
class PurrallaxWallpaperService : WallpaperService() {
    override fun onCreateEngine(): Engine = VideoEngine()

    private inner class VideoEngine : Engine(), SharedPreferences.OnSharedPreferenceChangeListener {
        private val running = AtomicBoolean(false)
        private val staticRenderRunning = AtomicBoolean(false)
        private var decodeThread: Thread? = null
        private var staticThread: Thread? = null
        private var coreState = PurrCoreBridge.initEngine()
        private var currentUri: String? = null
        private var renderedUri: String? = null
        private var receiverRegistered = false
        private val prefs by lazy { getSharedPreferences("purrallax", MODE_PRIVATE) }
        private val powerManager by lazy { getSystemService(POWER_SERVICE) as PowerManager }

        // Cached system & preference state (avoids per-frame Binder IPC & SharedPreferences reads)
        @Volatile private var screenInteractive = true
        @Volatile private var powerSaveMode = false
        @Volatile private var charging = false
        @Volatile private var pauseBatteryPref = false
        @Volatile private var ecoModePref = false
        @Volatile private var fpsCapPref = 0

        private val powerReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                val action = intent?.action ?: return
                when (action) {
                    Intent.ACTION_SCREEN_OFF -> {
                        screenInteractive = false
                        stopPlayback()
                    }
                    Intent.ACTION_SCREEN_ON -> {
                        screenInteractive = true
                        applyPlaybackState()
                    }
                    Intent.ACTION_USER_PRESENT -> {
                        screenInteractive = powerManager.isInteractive
                        applyPlaybackState()
                    }
                    PowerManager.ACTION_POWER_SAVE_MODE_CHANGED -> {
                        powerSaveMode = powerManager.isPowerSaveMode
                        charging = queryChargingSticky()
                        applyPlaybackState()
                    }
                    Intent.ACTION_POWER_CONNECTED -> {
                        charging = true
                        applyPlaybackState()
                    }
                    Intent.ACTION_POWER_DISCONNECTED -> {
                        charging = false
                        applyPlaybackState()
                    }
                }
            }
        }

        private fun refreshCachedPrefs() {
            pauseBatteryPref = prefs.getBoolean("pause_battery", false)
            ecoModePref = prefs.getBoolean("eco_mode", false)
            val fpsCapStr = prefs.getString("fps_cap", "Auto") ?: "Auto"
            fpsCapPref = if (fpsCapStr == "Auto") 0 else (fpsCapStr.toIntOrNull() ?: 0)
        }

        private fun selectedVideoUri(): Uri? {
            // In the Live Wallpaper Picker preview, ALWAYS preview the newly chosen video_uri!
            val raw = if (isPreview) {
                prefs.getString("video_uri", null)?.takeIf { it.isNotBlank() }
                    ?: prefs.getString("applied_uri", null)?.takeIf { it.isNotBlank() }
            } else {
                prefs.getString("applied_uri", null)?.takeIf { it.isNotBlank() }
                    ?: prefs.getString("video_uri", null)?.takeIf { it.isNotBlank() }
            } ?: return null
            return Uri.parse(raw)
        }

        private fun queryChargingSticky(): Boolean {
            val sticky = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED)) ?: return false
            val plugged = sticky.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0)
            val status = sticky.getIntExtra(BatteryManager.EXTRA_STATUS, -1)
            return plugged != 0 ||
                status == BatteryManager.BATTERY_STATUS_CHARGING ||
                status == BatteryManager.BATTERY_STATUS_FULL
        }

        private fun shouldPauseForBattery(): Boolean {
            // Never freeze the Live Wallpaper Picker preview — always play live in preview!
            if (isPreview) return false
            return pauseBatteryPref && powerSaveMode && !charging
        }

        private fun shouldStopDecoding(): Boolean {
            if (isPreview) return false
            return !screenInteractive || !isVisible || (pauseBatteryPref && powerSaveMode && !charging)
        }

        private fun applyPlaybackState() {
            val uri = selectedVideoUri() ?: run {
                stopPlayback()
                return
            }
            if (!isPreview && (!isVisible || !screenInteractive)) {
                stopPlayback()
                return
            }
            if (shouldPauseForBattery()) {
                stopPlayback()
                if (renderedUri != uri.toString()) {
                    renderSingleStaticFrame(uri)
                }
            } else {
                startPlaybackIfReady()
            }
        }

        override fun onCreate(surfaceHolder: SurfaceHolder) {
            super.onCreate(surfaceHolder)
            screenInteractive = powerManager.isInteractive
            powerSaveMode = powerManager.isPowerSaveMode
            charging = queryChargingSticky()
            refreshCachedPrefs()
            prefs.registerOnSharedPreferenceChangeListener(this)
            val filter = IntentFilter().apply {
                addAction(Intent.ACTION_SCREEN_OFF)
                addAction(Intent.ACTION_SCREEN_ON)
                addAction(Intent.ACTION_USER_PRESENT)
                addAction(PowerManager.ACTION_POWER_SAVE_MODE_CHANGED)
                addAction(Intent.ACTION_POWER_CONNECTED)
                addAction(Intent.ACTION_POWER_DISCONNECTED)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(powerReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
            } else {
                registerReceiver(powerReceiver, filter)
            }
            receiverRegistered = true
        }

        override fun onSharedPreferenceChanged(sp: SharedPreferences?, key: String?) {
            when (key) {
                "applied_uri", "video_uri" -> {
                    // Never disturb an already-applied home screen wallpaper when video_uri
                    // changes solely for the Live Wallpaper Picker preview (or cancel rollback).
                    if (!isPreview && key == "video_uri" &&
                        !prefs.getString("applied_uri", null).isNullOrBlank()) {
                        return
                    }
                    val next = selectedVideoUri()?.toString()
                    if (next != currentUri || next != renderedUri || !running.get()) {
                        renderedUri = null
                        stopPlayback()
                        applyPlaybackState()
                    }
                }
                "pause_battery" -> {
                    refreshCachedPrefs()
                    applyPlaybackState()
                }
                "fps_cap", "eco_mode" -> {
                    refreshCachedPrefs()
                }
            }
        }

        override fun onVisibilityChanged(visible: Boolean) {
            coreState = PurrCoreBridge.stepEngine(coreState, SIGNAL_OCCLUDED, if (visible) 0L else 1L)
            if (visible) {
                screenInteractive = powerManager.isInteractive
                applyPlaybackState()
            } else {
                stopPlayback()
            }
        }

        override fun onSurfaceCreated(holder: SurfaceHolder) {
            super.onSurfaceCreated(holder)
            renderedUri = null
            screenInteractive = powerManager.isInteractive
            if (isPreview || (isVisible && screenInteractive)) {
                applyPlaybackState()
            } else {
                // Pre-warm static frame on brand-new surface so launcher never flashes black
                selectedVideoUri()?.let { renderSingleStaticFrame(it) }
            }
        }

        override fun onSurfaceDestroyed(holder: SurfaceHolder) {
            stopPlayback()
            renderedUri = null
            super.onSurfaceDestroyed(holder)
        }

        override fun onDestroy() {
            if (receiverRegistered) {
                try { unregisterReceiver(powerReceiver) } catch (_: IllegalArgumentException) {}
                receiverRegistered = false
            }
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
            // Ensure any in-flight static poster render releases MediaCodec before starting live decode
            staticThread?.let { t ->
                try { t.join(500) } catch (_: InterruptedException) {}
            }
            staticThread = null
            currentUri = uri.toString()

            decodeThread = Thread({
                decodeLoop(uri, surface, singleFrameOnly = false)
            }, "purrallax-codec").apply { start() }
        }

        private fun renderSingleStaticFrame(uri: Uri) {
            val surface = surfaceHolder?.surface ?: return
            if (renderedUri == uri.toString()) return
            if (!surface.isValid || running.get() || staticRenderRunning.getAndSet(true)) return
            staticThread = Thread({
                try {
                    decodeLoop(uri, surface, singleFrameOnly = true)
                } finally {
                    staticRenderRunning.set(false)
                }
            }, "purrallax-poster").apply { start() }
        }

        private fun stopPlayback() {
            running.set(false)
            decodeThread?.let { t ->
                t.interrupt()
                try { t.join(600) } catch (_: InterruptedException) {}
            }
            decodeThread = null
            staticThread?.let { t ->
                t.interrupt()
                try { t.join(500) } catch (_: InterruptedException) {}
            }
            staticThread = null
            currentUri = null
        }

        private fun decodeLoop(uri: Uri, surface: Surface, singleFrameOnly: Boolean) {
            val extractor = MediaExtractor()
            var codec: MediaCodec? = null
            var fis: FileInputStream? = null
            try {
                if (uri.scheme == "file" && !uri.path.isNullOrBlank()) {
                    val f = File(uri.path!!)
                    fis = FileInputStream(f)
                    extractor.setDataSource(fis.fd)
                } else {
                    extractor.setDataSource(this@PurrallaxWallpaperService, uri, null)
                }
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
                // Preserve aspect ratio with hardware center-crop so portrait/landscape videos
                // never stretch vertically to fill the WallpaperService surface.
                try {
                    codec.setVideoScalingMode(MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING)
                } catch (_: Throwable) {}

                val info = MediaCodec.BufferInfo()
                var lastRenderNs = 0L
                var startNs = 0L
                var firstPtsUs = -1L
                var inputEos = false
                while (singleFrameOnly || (running.get() && !Thread.currentThread().isInterrupted)) {
                    if (!singleFrameOnly && shouldStopDecoding()) break
                    val baseCap = fpsCapPref
                    val fpsCap = when {
                        ecoModePref && (baseCap == 0 || baseCap > 15) -> 15
                        else -> baseCap
                    }
                    val minFrameNs = if (fpsCap <= 0) 0L else 1_000_000_000L / fpsCap.coerceIn(12, 240)
                    val outWaitUs = if (fpsCap in 1..30) 40_000L else 25_000L

                    if (!inputEos) {
                        val inIdx = codec.dequeueInputBuffer(0L)
                        if (inIdx >= 0) {
                            val buf = codec.getInputBuffer(inIdx) ?: continue
                            val sampleSize = extractor.readSampleData(buf, 0)
                            if (sampleSize < 0) {
                                codec.queueInputBuffer(inIdx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                                inputEos = true
                            } else {
                                codec.queueInputBuffer(inIdx, 0, sampleSize, extractor.sampleTime, 0)
                                extractor.advance()
                            }
                        }
                    }

                    val outIdx = codec.dequeueOutputBuffer(info, outWaitUs)
                    if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        try {
                            codec.setVideoScalingMode(MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING)
                        } catch (_: Throwable) {}
                    } else if (outIdx >= 0) {
                        val isOutEos = (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0
                        if (singleFrameOnly) {
                            if (surface.isValid && info.size > 0) {
                                codec.releaseOutputBuffer(outIdx, true)
                                renderedUri = uri.toString()
                                break
                            } else {
                                codec.releaseOutputBuffer(outIdx, false)
                                if (isOutEos) break
                            }
                            continue
                        }

                        if (info.size > 0) {
                            val nowBefore = System.nanoTime()
                            if (firstPtsUs < 0L || info.presentationTimeUs < firstPtsUs) {
                                firstPtsUs = info.presentationTimeUs
                                startNs = nowBefore
                            }
                            val relNs = (info.presentationTimeUs - firstPtsUs) * 1_000L
                            var targetNs = startNs + relNs
                            val aheadNs = targetNs - nowBefore
                            // Guard against stale/corrupt PTS jumps so playback can never freeze
                            if (aheadNs > 1_500_000_000L || aheadNs < -1_500_000_000L) {
                                startNs = nowBefore - relNs
                                targetNs = nowBefore
                            }
                            while (running.get()) {
                                val remMs = (targetNs - System.nanoTime()) / 1_000_000L
                                if (remMs <= 1L) break
                                if (shouldStopDecoding()) break
                                try {
                                    Thread.sleep(remMs.coerceAtMost(50L))
                                } catch (_: InterruptedException) {
                                    break
                                }
                            }
                            if (!running.get() || shouldStopDecoding()) {
                                codec.releaseOutputBuffer(outIdx, false)
                                break
                            }
                            val nowNs = System.nanoTime()
                            val render = (lastRenderNs == 0L) || (nowNs - lastRenderNs >= minFrameNs - 1_500_000L)
                            codec.releaseOutputBuffer(outIdx, render)
                            if (render) {
                                lastRenderNs = nowNs
                                renderedUri = uri.toString()
                            }
                        } else {
                            codec.releaseOutputBuffer(outIdx, false)
                        }

                        if (isOutEos) {
                            // Clean hardware decoder flush before looping (required on MediaTek c2.mtk.*)
                            extractor.seekTo(0, MediaExtractor.SEEK_TO_PREVIOUS_SYNC)
                            codec.flush()
                            try {
                                codec.setVideoScalingMode(MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING)
                            } catch (_: Throwable) {}
                            inputEos = false
                            firstPtsUs = -1L
                            startNs = 0L
                            lastRenderNs = 0L
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w("Purrallax", "decodeLoop failed for $uri: ${t.message}")
            } finally {
                try { codec?.stop() } catch (_: Throwable) {}
                try { codec?.release() } catch (_: Throwable) {}
                try { fis?.close() } catch (_: Throwable) {}
                extractor.release()
                if (!singleFrameOnly) running.set(false)
            }
        }
    }

    companion object {
        const val SIGNAL_OCCLUDED = 4
    }
}
