package dev.purrallax.app

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.os.Handler
import android.os.Looper
import android.view.View
import kotlin.math.min
import kotlin.math.sin

/** Animated 3-plane Purrallax brand mark (0% CPU when stopped). */
class LogoLoaderView(context: Context, private val sizePx: Int, private val animate: Boolean = true) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val handler = Handler(Looper.getMainLooper())
    private var phase = 0.0
    private var running = false

    private val ticker = object : Runnable {
        override fun run() {
            if (!running) return
            phase += 0.14
            invalidate()
            handler.postDelayed(this, 16L)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(sizePx, sizePx)
    }

    fun start() {
        if (!animate || running) return
        running = true
        handler.post(ticker)
    }

    fun stop() {
        running = false
        handler.removeCallbacks(ticker)
    }

    override fun onDetachedFromWindow() {
        stop()
        super.onDetachedFromWindow()
    }

    private fun drawPlane(canvas: Canvas, ox: Float, oy: Float, color: Int) {
        val p = Path().apply {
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
        canvas.save()
        canvas.translate(ox, oy)
        paint.color = color
        canvas.drawPath(p, paint)
        canvas.restore()
    }

    override fun onDraw(canvas: Canvas) {
        val s = min(width, height) / 512f
        canvas.save()
        canvas.translate((width - 512f * s) / 2f, (height - 512f * s) / 2f)
        canvas.scale(s, s)
        val w1 = (sin(phase) * 14.0).toFloat()
        val w2 = (sin(phase - 0.85) * 14.0).toFloat()
        val w3 = (sin(phase - 1.70) * 14.0).toFloat()
        drawPlane(canvas, 186f, 130f + w3, Color.argb(235, 61, 61, 69))
        drawPlane(canvas, 162f, 150f + w2, Color.argb(245, 117, 117, 130))
        drawPlane(canvas, 138f, 170f + w1, Color.rgb(245, 245, 247))
        canvas.restore()
    }
}
