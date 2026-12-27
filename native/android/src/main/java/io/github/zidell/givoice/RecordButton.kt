package io.github.zidell.givoice

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.SystemClock
import android.view.MotionEvent
import android.widget.Button
import java.util.Locale
import kotlin.math.sqrt

internal class RecordButton(context: Context) : Button(context) {
    var begin: (() -> Boolean)? = null
    var cancelRecording: (() -> Unit)? = null
    private var down: Long? = null
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE }
    private val dp = resources.displayMetrics.density
    private val bars = FloatArray(9)
    private var started = 0L
    private val inset = (12 * dp).toInt()

    init {
        maxLines = 1
        setAutoSizeTextTypeUniformWithConfiguration(12, 18, 1, android.util.TypedValue.COMPLEX_UNIT_SP)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                down = if (begin?.invoke() == true) event.eventTime else null
            }
            MotionEvent.ACTION_UP -> {
                val time = down
                down = null
                if (time != null && event.eventTime - time >= 1000) performClick()
            }
            MotionEvent.ACTION_CANCEL -> {
                if (down != null) cancelRecording?.invoke()
                down = null
            }
        }
        return true
    }

    override fun performClick(): Boolean = super.performClick()

    fun reset() {
        down = null
        started = 0L
        bars.fill(0f)
        setPadding(inset, 0, inset, 0)
    }

    fun sample(amplitude: Int) {
        val now = SystemClock.elapsedRealtime()
        if (started == 0L) {
            started = now
            setPadding(inset + (32 * dp).toInt(), 0, inset, 0)
        }
        val seconds = (now - started) / 1000
        text = String.format(Locale.ROOT, "■ %02d:%02d", seconds / 60, seconds % 60)
        bars.copyInto(bars, 0, 1)
        bars[bars.lastIndex] = sqrt((amplitude / 32767f).coerceIn(0f, 1f))
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        if (started == 0L) return
        bars.forEachIndexed { i, value ->
            val x = inset + 3 * i * dp
            val h = (1.5f + 13 * value) * dp
            canvas.drawRoundRect(x, height / 2f - h, x + 2 * dp, height / 2f + h, dp, dp, paint)
        }
    }
}
