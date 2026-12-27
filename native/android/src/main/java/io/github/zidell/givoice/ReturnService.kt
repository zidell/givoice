package io.github.zidell.givoice

import android.accessibilityservice.AccessibilityService
import android.content.ComponentName
import android.graphics.PixelFormat
import android.graphics.Rect
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.view.Gravity
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityWindowInfo
import android.widget.Button
import java.lang.ref.WeakReference

// Only follow switches initiated by our own keyboard. A manual IME change must stick.
class ReturnService : AccessibilityService() {
    companion object {
        private var active = WeakReference<ReturnService>(null)
        fun followSwitch(target: String) = active.get()?.start(target)
        fun reset() = active.get()?.clear()
    }

    private val handler = Handler(Looper.getMainLooper())
    private val wm by lazy { requireNotNull(getSystemService(WindowManager::class.java)) }
    private var target: String? = null
    private var seenKeyboard = false
    private var attempts = 0
    private var button: Button? = null
    private val restore = Runnable {
        if (selected() == target && keyboard() == null) returnNow()
    }
    private val refresh = Runnable { refreshWindow() }

    private fun refreshWindow() {
        if (selected() != target) {
            clear()
        } else {
            val window = keyboard()
            handler.removeCallbacks(restore)
            if (window == null) {
                hide()
                if (seenKeyboard) handler.postDelayed(restore, 400)
                else if (++attempts < 20) handler.postDelayed(refresh, 200)
                else clear()
            } else {
                seenKeyboard = true
                val bounds = Rect()
                window.getBoundsInScreen(bounds)
                show(bounds.top)
            }
        }
    }

    private fun selected() = Settings.Secure.getString(contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD)
    private fun keyboard() = windows.firstOrNull { it.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD }

    override fun onServiceConnected() { active = WeakReference(this) }

    private fun start(id: String) {
        clear()
        target = id
        handler.postDelayed(refresh, 350)
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent) {
        if (target != null && !handler.hasCallbacks(refresh)) handler.postDelayed(refresh, 100)
    }

    private fun returnNow() {
        if (target != null && selected() == target) {
            softKeyboardController.switchToInputMethod(ComponentName(this, VoiceIme::class.java).flattenToShortString())
        }
        clear()
    }

    private fun show(top: Int) {
        val size = (52 * resources.displayMetrics.density).toInt()
        val layout = WindowManager.LayoutParams(size, size,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
            PixelFormat.TRANSLUCENT).apply {
            gravity = Gravity.TOP or Gravity.END
            y = (top - size - wm.currentWindowMetrics.windowInsets
                .getInsets(android.view.WindowInsets.Type.statusBars()).top).coerceAtLeast(0)
        }
        val existing = button
        if (existing == null) {
            button = Button(this).apply {
                text = "🎙︎"
                setTextColor(android.graphics.Color.WHITE)
                textSize = 22f
                background = android.graphics.drawable.GradientDrawable().apply {
                    shape = android.graphics.drawable.GradientDrawable.OVAL
                    setColor(android.graphics.Color.rgb(15, 112, 101))
                    setStroke(3, android.graphics.Color.WHITE)
                }
                contentDescription = "Givoice 복귀"
                setPadding(0, 0, 0, 0)
                setOnClickListener { returnNow() }
                setOnLongClickListener { clear(); true }
                wm.addView(this, layout)
            }
        } else if ((existing.layoutParams as WindowManager.LayoutParams).y != layout.y) {
            wm.updateViewLayout(existing, layout)
        }
    }

    private fun hide() {
        button?.let { wm.removeView(it) }
        button = null
    }

    private fun clear() {
        target = null
        seenKeyboard = false
        attempts = 0
        handler.removeCallbacksAndMessages(null)
        hide()
    }

    override fun onInterrupt() = clear()
    override fun onDestroy() {
        clear()
        if (active.get() === this) active.clear()
        super.onDestroy()
    }
}
