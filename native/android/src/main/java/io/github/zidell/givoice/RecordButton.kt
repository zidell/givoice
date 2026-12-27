package io.github.zidell.givoice

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.os.SystemClock
import android.view.MotionEvent
import android.widget.Button
import java.util.Locale

internal class RecordButton(context: Context) : Button(context) {
    var begin: (() -> Boolean)? = null
    var cancelRecording: (() -> Unit)? = null
    private var down: Long? = null
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE }
    private val bounds = Rect()
    private val dp = resources.displayMetrics.density
    private val bars = FloatArray(5)
    private var started = 0L
    private var displayedSeconds = -1L
    var elapsedLabel = "00:00"
        private set
    private val inset = (12 * dp).toInt()

    init {
        maxLines = 1
        setAutoSizeTextTypeUniformWithConfiguration(12, 18, 1, android.util.TypedValue.COMPLEX_UNIT_SP)
    }

    fun style(running: Boolean, retry: Boolean = false, busy: Boolean = false) {
        background = android.graphics.drawable.GradientDrawable().apply {
            cornerRadius = 26 * dp
            setColor(when {
                running -> Color.rgb(180, 38, 59)
                retry -> Color.rgb(151, 73, 12)
                busy -> Color.rgb(66, 78, 96)
                else -> Color.rgb(15, 112, 101)
            })
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (begin == null) return false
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
        displayedSeconds = -1L
        elapsedLabel = "00:00"
        bars.fill(0f)
        setPadding(inset, 0, inset, 0)
    }

    fun sample(levels: DoubleArray) {
        val now = SystemClock.elapsedRealtime()
        if (started == 0L) {
            started = now
            setPadding(inset + (38 * dp).toInt(), 0, inset, 0)
        }
        val seconds = (now - started) / 1000
        if (seconds != displayedSeconds) {
            displayedSeconds = seconds
            elapsedLabel = String.format(Locale.ROOT, "%02d:%02d", seconds / 60, seconds % 60)
        }
        if (text != elapsedLabel) text = elapsedLabel
        for (i in bars.indices) bars[i] = levels[i].toFloat()
        invalidate()
    }

    private fun drawCentered(canvas: Canvas, label: String, start: Int, end: Int, x: Float) {
        val font = getPaint()
        font.getTextBounds(label, start, end, bounds)
        canvas.drawText(label, start, end, x, height / 2f - bounds.exactCenterY(), font)
    }

    override fun onDraw(canvas: Canvas) {
        val label = text.toString()
        // Symbols, Hangul and digits have different visible centers on the same baseline.
        if (label.startsWith("● ") || label == elapsedLabel) {
            val font = getPaint()
            font.color = currentTextColor
            val x = (width + paddingLeft - paddingRight - font.measureText(label)) / 2f
            if (label == elapsedLabel) drawCentered(canvas, label, 0, label.length, x)
            else {
                drawCentered(canvas, label, 0, 1, x)
                drawCentered(canvas, label, 1, label.length, x + font.measureText(label, 0, 1))
            }
        } else {
            super.onDraw(canvas)
        }
        if (started == 0L) return
        bars.forEachIndexed { i, value ->
            val x = inset + (7 + 5 * i) * dp
            val h = (1.5f + 13 * value) * dp
            canvas.drawRoundRect(x, height / 2f - h, x + 3 * dp, height / 2f + h, dp, dp, paint)
        }
    }
}
