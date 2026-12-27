package io.github.zidell.givoice

import android.accessibilityservice.AccessibilityService
import android.content.ComponentName
import android.database.ContentObserver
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

// Offer the button for any visible typing keyboard. Only auto-return after our own switch.
class ReturnService : AccessibilityService() {
    companion object {
        private var active = WeakReference<ReturnService>(null)
        private val listeners = java.util.WeakHashMap<() -> Unit, Unit>()
        fun connected() = active.get() != null
        fun observe(listener: () -> Unit) { listeners[listener] = Unit }
        fun removeObserver(listener: () -> Unit) { listeners.remove(listener) }
        fun activeRoot() = active.get()?.rootInActiveWindow
        fun followSwitch(target: String) = active.get()?.start(target)
    }

    private val handler = Handler(Looper.getMainLooper())
    private val wm by lazy { requireNotNull(getSystemService(WindowManager::class.java)) }
    private var target: String? = null
    private var seenKeyboard = false
    private val voiceId by lazy { ComponentName(this, VoiceIme::class.java).flattenToShortString() }
    private var dismissed = false
    private val observer = object : ContentObserver(handler) {
        override fun onChange(selfChange: Boolean) {
            dismissed = false
            scheduleRefresh()
        }
    }
    private var button: Button? = null
    private val restore = Runnable {
        if (target != null && selected() == target && keyboard() == null) returnNow()
    }
    private val refresh = Runnable { refreshWindow() }

    private fun refreshWindow() {
        val id = selected()
        if (id != target && seenKeyboard) {
            target = null
            seenKeyboard = false
        }
        val window = keyboard()
        if (id.isNullOrEmpty() || id == voiceId || window == null) {
            hide()
            dismissed = false
            if (seenKeyboard && id == target && !handler.hasCallbacks(restore)) {
                handler.postDelayed(restore, 400)
            }
            return
        }
        handler.removeCallbacks(restore)
        if (id != target) target = null
        seenKeyboard = target != null
        if (dismissed) return
        val bounds = Rect()
        window.getBoundsInScreen(bounds)
        if (!bounds.isEmpty) show(bounds.top)
    }

    private fun selected() = Settings.Secure.getString(contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD)
    private fun keyboard() = windows.firstOrNull { it.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD }

    override fun onServiceConnected() {
        active = WeakReference(this)
        listeners.keys.toList().forEach { it() }
        contentResolver.registerContentObserver(
            Settings.Secure.getUriFor(Settings.Secure.DEFAULT_INPUT_METHOD), false, observer)
        scheduleRefresh()
    }

    private fun start(id: String) {
        clear()
        target = id
        handler.postDelayed(refresh, 350)
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent) = scheduleRefresh()

    private fun scheduleRefresh() {
        if (!handler.hasCallbacks(refresh)) handler.postDelayed(refresh, 100)
    }

    private fun returnNow() {
        if (selected() != voiceId && !softKeyboardController.switchToInputMethod(voiceId)) {
            getSystemService(android.view.inputmethod.InputMethodManager::class.java)?.showInputMethodPicker()
        }
        clear()
    }

    private fun show(top: Int) {
        val size = (52 * resources.displayMetrics.density).toInt()
        // Inset the artwork to 46dp without shrinking the 52dp touch target.
        val inset = (3 * resources.displayMetrics.density).toInt()
        val gap = (12 * resources.displayMetrics.density).toInt() - inset
        val layout = WindowManager.LayoutParams(size, size,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
            PixelFormat.TRANSLUCENT).apply {
            alpha = 0.5f
            gravity = Gravity.TOP or Gravity.END
            x = gap
            y = (top - size - gap - wm.currentWindowMetrics.windowInsets
                .getInsets(android.view.WindowInsets.Type.statusBars()).top).coerceAtLeast(0)
        }
        val existing = button
        if (existing == null) {
            button = Button(this).apply {
                text = "🎙︎"
                setTextColor(android.graphics.Color.WHITE)
                textSize = 19.5f
                val circle = android.graphics.drawable.GradientDrawable().apply {
                    shape = android.graphics.drawable.GradientDrawable.OVAL
                    setColor(android.graphics.Color.rgb(15, 112, 101))
                    setStroke(3, android.graphics.Color.WHITE)
                }
                background = android.graphics.drawable.InsetDrawable(circle, inset)
                contentDescription = "Givoice 복귀"
                setPadding(0, 0, 0, 0)
                setOnClickListener { returnNow() }
                setOnLongClickListener { clear(); dismissed = true; true }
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
        dismissed = false
        handler.removeCallbacksAndMessages(null)
        hide()
    }

    override fun onInterrupt() = clear()
    override fun onDestroy() {
        contentResolver.unregisterContentObserver(observer)
        clear()
        if (active.get() === this) {
            active.clear()
            listeners.keys.toList().forEach { it() }
        }
        super.onDestroy()
    }
}
