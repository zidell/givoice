package io.github.zidell.givoice

import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.os.SystemClock
import android.view.View
import android.view.Gravity
import android.widget.PopupWindow
import kotlin.math.min
import kotlin.math.pow

// All recording indicators belong to the button below, not the caption.
private const val PADDING = 12f
private const val INSETS = PADDING * 2

/** Linux minimal caption motion, in logical pixels. */
internal class BubbleMotion {
    private var goal = 0f
    private var reach = 0f
    var width = 0f
        private set
    var scroll = 0f
        private set

    fun advance(available: Float, length: Float, speaking: Boolean, frames: Float, recording: Boolean) {
        val room = (available - INSETS).coerceIn(0f, 379f)
        goal = maxOf(goal, length + if (speaking && length > 0) 12f else 0f)
        reach = if (recording) goal - (goal - reach) * 0.85f.pow(frames) else goal
        if (goal - reach < 0.1f) reach = goal
        width = if (length == 0f) 0f else min(available, INSETS + min(room, reach))
        scroll = maxOf(0f, reach - room)
    }

    fun moving() = reach < goal
}

internal class LiveBubble(private val anchor: View) : View(anchor.context) {
    // A non-interactive subwindow of the IME. Never resize its input view,
    // request overlay permission, take focus or intercept taps on the editor.
    private val popup = PopupWindow(this, 0, context.px(46), false).apply {
        isTouchable = false
        isOutsideTouchable = false
        setIsLaidOutInScreen(true)
        isClippingEnabled = false
        inputMethodMode = PopupWindow.INPUT_METHOD_NOT_NEEDED
        animationStyle = 0
    }
    private val location = IntArray(2)

    private fun position() {
        if (line.isEmpty() || !anchor.isAttachedToWindow || anchor.width == 0) {
            popup.dismiss()
            return
        }
        anchor.getLocationOnScreen(location)
        val x = location[0]
        val y = location[1] - popup.height
        if (popup.isShowing) {
            popup.update(x, y, anchor.width, popup.height)
        } else {
            popup.width = anchor.width
            popup.showAtLocation(anchor, Gravity.TOP or Gravity.LEFT, x, y)
        }
    }

    init {
        anchor.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
            if (popup.isShowing) position()
        }
        anchor.addOnAttachStateChangeListener(object : OnAttachStateChangeListener {
            override fun onViewAttachedToWindow(v: View) = Unit
            override fun onViewDetachedFromWindow(v: View) = reset()
        })
    }

    private val density = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 14f }
    private fun baseline(sample: String) = Rect().also {
        paint.getTextBounds(sample, 0, sample.length, it)
    }.let { 15f - it.exactCenterY() }
    private val captionY = baseline("가")
    private var level = 0f
    private var recording = true
    private var motion = BubbleMotion()
    private var lastFrame = 0L
    private var line = ""
    private var length = 0f
    private var underline = 0f
    private var settled = 0

    fun reset() {
        motion = BubbleMotion()
        recording = true
        level = 0f
        lastFrame = 0
        popup.dismiss()
        line = ""
        contentDescription = null
        length = 0f
        settled = 0
        invalidate()
    }

    fun sample(volume: Float) {
        level = volume.coerceIn(0f, 1f)
        invalidate()
    }

    fun finish() {
        recording = false
        invalidate()
    }

    fun caption(text: String, confirmed: Int) {
        if (line == text && confirmed == settled) {
            if (line.isNotEmpty() && !popup.isShowing) position()
            return
        }
        settled = confirmed
        val next = text.replace('\n', ' ')
        if (line != next) {
            line = next
            if (line.isEmpty() || !popup.isShowing) position()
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
        paint.color = Color.WHITE
        if (line.isNotEmpty()) {
            canvas.clipRect(PADDING, 0f, w - PADDING, 30f)
            val start = PADDING - motion.scroll
            canvas.drawText(line, start, captionY, paint)
            if (underline < length) canvas.drawRect(start + underline, captionY + 2f,
                start + length, captionY + 3f, paint)
        }
        canvas.restore()
        if (motion.moving()) postInvalidateOnAnimation()
    }
}
