package io.github.zidell.givoice

import android.content.Context
import android.os.Build
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.widget.Button

internal class BackspaceButton(context: Context) : Button(context) {
    private val repeat = object : Runnable {
        override fun run() {
            if (!isPressed || !isShown) return
            performClick()
            if (isPressed) postDelayed(this, 75)
        }
    }

    init {
        isSoundEffectsEnabled = false
    }

    override fun performClick(): Boolean {
        val tick = if (Build.VERSION.SDK_INT >= 34) HapticFeedbackConstants.SEGMENT_FREQUENT_TICK
            else HapticFeedbackConstants.CLOCK_TICK
        performHapticFeedback(tick)
        return super.performClick()
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                stopRepeating()
                isPressed = true
                performClick()
                if (isPressed) postDelayed(repeat, 400)
            }
            MotionEvent.ACTION_MOVE -> if (event.x < 0 || event.x >= width || event.y < 0 || event.y >= height)
                stopRepeating()
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_POINTER_DOWN,
            MotionEvent.ACTION_OUTSIDE -> stopRepeating()
        }
        return true
    }

    fun stopRepeating() {
        removeCallbacks(repeat)
        isPressed = false
    }

    override fun onDetachedFromWindow() {
        stopRepeating()
        super.onDetachedFromWindow()
    }
}
