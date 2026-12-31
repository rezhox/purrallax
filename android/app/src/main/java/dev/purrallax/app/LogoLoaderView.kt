package dev.purrallax.app

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.os.SystemClock
import android.view.View
import kotlin.math.min
import kotlin.math.sin

/**
 * Animated 3-plane Purrallax brand mark matching Linux `PurrallaxLogoLoader`.
 * Uses vsync-locked `postOnAnimation` + monotonic time phase so motion is silky
 * and identical speed across 60Hz, 90Hz, and 120Hz displays (0% CPU when stopped).
 */
class LogoLoaderView(
    context: Context,
    private val sizePx: Int,
    private val animate: Boolean = true,
) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val planePath = Path().apply {
        moveTo(0f, 30f)
        cubicTo(0f, 11f, 10f, 3f, 24f, 12f)
        lineTo(58f, 34f)
        cubicTo(76f, 31f, 112f, 31f, 130f, 34f)
        lineTo(164f, 12f)
        cubicTo(178f, 3f, 188f, 11f, 188f, 30f)
        lineTo(188f, 158f)
        cubicTo(188f, 194f, 166f, 212f, 134f, 212f)
        lineTo(54f, 212f)
        cubicTo(22f, 212f, 0f, 194f, 0f, 158f)
        close()
    }
    private var startMs = 0L
    private var phase = 0.0
    private var running = false

    private val frameTick = object : Runnable {
        override fun run() {
            if (!running) return
            val elapsed = (SystemClock.uptimeMillis() - startMs).coerceAtLeast(0L)
            // Matches Linux PurrallaxLogoLoader speed (0.14 rad per 16ms = 8.75 rad/s)
            phase = elapsed * 0.00875
            invalidate()
            postOnAnimation(this)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(sizePx, sizePx)
    }

    fun start() {
        if (!animate || running) return
        running = true
        startMs = SystemClock.uptimeMillis()
        removeCallbacks(frameTick)
        postOnAnimation(frameTick)
    }

    fun stop() {
        running = false
        removeCallbacks(frameTick)
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        if (animate && running) {
            removeCallbacks(frameTick)
            postOnAnimation(frameTick)
        }
    }

    override fun onDetachedFromWindow() {
        stop()
        super.onDetachedFromWindow()
    }

    private fun drawPlane(canvas: Canvas, ox: Float, oy: Float, color: Int) {
        canvas.save()
        canvas.translate(ox, oy)
        paint.color = color
        canvas.drawPath(planePath, paint)
        canvas.restore()
    }

    override fun onDraw(canvas: Canvas) {
        val s = min(width, height) / 512f
        canvas.save()
        canvas.translate((width - 512f * s) / 2f, (height - 512f * s) / 2f)
        canvas.scale(s, s)
        val w1 = (sin(phase) * 18.0).toFloat()
        val w2 = (sin(phase - 0.85) * 18.0).toFloat()
        val w3 = (sin(phase - 1.70) * 18.0).toFloat()
        drawPlane(canvas, 186f, 130f + w3, Color.argb(235, 61, 61, 69))
        drawPlane(canvas, 162f, 150f + w2, Color.argb(245, 117, 117, 130))
        drawPlane(canvas, 138f, 170f + w1, Color.rgb(245, 245, 247))
        canvas.restore()
    }
}
