package io.github.zidell.givoice

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.os.SystemClock
import android.view.View
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.pow

/** Linux minimal widget geometry, in logical pixels. */
internal class BubbleMotion {
    private var goal = 0f
    private var reach = 0f
    var width = 69f
        private set
    var scroll = 0f
        private set

    fun advance(available: Float, length: Float, speaking: Boolean, frames: Float, recording: Boolean) {
        val room = (available - 86f).coerceIn(0f, 379f)
        goal = maxOf(goal, length + if (speaking && length > 0) 12f else 0f)
        reach = if (recording) goal - (goal - reach) * 0.85f.pow(frames) else goal
        if (goal - reach < 0.1f) reach = goal
        width = min(available, if (goal == 0f) 69f else 86f + min(room, reach))
        scroll = maxOf(0f, reach - room)
    }

    fun moving() = reach < goal
}

internal class LiveBubble(context: Context) : View(context) {
    private val density = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 14f }
    private fun baseline(sample: String) = Rect().also {
        paint.getTextBounds(sample, 0, sample.length, it)
    }.let { 15f - it.exactCenterY() }
    private val clockY = baseline("00:00")
    private val captionY = baseline("가")
    private val clockScale = min(1f, 44f / paint.measureText("00:00"))
    private var clock = "00:00"
    private var level = 0f
    private var recording = true
    private var motion = BubbleMotion()
    private var lastFrame = 0L
    private var line = ""
    private var length = 0f
    private var underline = 0f
    private var settled = 0

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), context.px(46))
    }

    fun reset() {
        motion = BubbleMotion()
        clock = "00:00"
        recording = true
        level = 0f
        lastFrame = 0
        caption("", 0)
        invalidate()
    }

    fun sample(time: String, volume: Float) {
        clock = time
        level = volume.coerceIn(0f, 1f)
        invalidate()
    }

    fun finish() {
        recording = false
        invalidate()
    }

    fun caption(text: String, confirmed: Int) {
        if (line == text && confirmed == settled) return
        settled = confirmed
        val next = text.replace('\n', ' ')
        if (line != next) {
            line = next
            contentDescription = line
            length = paint.measureText(line)
        }
        underline = paint.measureText(line, 0, confirmed.coerceIn(0, line.length))
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val now = SystemClock.uptimeMillis()
        val frames = if (lastFrame == 0L) 1f else min(2f, (now - lastFrame) / 16f)
        lastFrame = now
        val available = (width / density - 24f).coerceAtLeast(0f)
        motion.advance(available, length, level * 24 >= 1, frames, recording)
        val w = motion.width
        canvas.save()
        canvas.scale(density, density)
        canvas.translate((width / density - w) / 2, 8f)
        paint.color = Color.argb(230, 26, 26, 26)
        canvas.drawRoundRect(0f, 0f, w, 30f, 15f, 15f, paint)
        if (recording) {
            paint.color = Color.rgb(255, 71, 71)
            canvas.drawCircle(14f, 15f, 3f + level * 3f, paint)
        } else {
            paint.color = Color.argb((153 + 76 * cos(now * Math.PI / 500)).toInt(), 255, 255, 255)
            canvas.drawCircle(14f, 15f, 4f, paint)
        }
        paint.color = Color.WHITE
        paint.textScaleX = clockScale
        canvas.drawText(clock, 25f, clockY, paint)
        paint.textScaleX = 1f
        if (line.isNotEmpty()) {
            canvas.clipRect(74f, 0f, w - 12f, 30f)
            val start = 74f - motion.scroll
            canvas.drawText(line, start, captionY, paint)
            if (underline < length) canvas.drawRect(start + underline, captionY + 2f,
                start + length, captionY + 3f, paint)
        }
        canvas.restore()
        if (motion.moving() || !recording) postInvalidateOnAnimation()
    }
}
