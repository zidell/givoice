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
import android.view.accessibility.AccessibilityNodeInfo as Node
import android.view.accessibility.AccessibilityWindowInfo
import android.widget.Button
import java.lang.ref.WeakReference

// Offer the button on any typing keyboard. Only password switches are temporary.
class ReturnService : AccessibilityService() {
    companion object {
        private var active = WeakReference<ReturnService>(null)
        private val listeners = java.util.WeakHashMap<() -> Unit, Unit>()
        fun connected() = active.get() != null
        fun refreshPosition() = active.get()?.scheduleRefresh()
        fun observe(listener: () -> Unit) { listeners[listener] = Unit }
        fun removeObserver(listener: () -> Unit) { listeners.remove(listener) }
        fun activeRoot() = active.get()?.rootInActiveWindow
        fun refreshSendControls() {
            // Only window changes are subscribed to. Inline buttons can change without one.
            if (android.os.Build.VERSION.SDK_INT >= 33) active.get()?.clearCache()
        }
        fun followSwitch(target: String, pkg: String, forPassword: Boolean) =
            active.get()?.start(target, pkg, forPassword)
        fun takeReturn(pkg: String): Node? = active.get()?.consume(pkg)
        fun restore(field: Node): Boolean {
            val root = activeRoot() ?: return false
            if (root.windowId != field.windowId || root.packageName != field.packageName ||
                !field.refresh() || !field.isVisibleToUser || !field.isEnabled ||
                !field.isEditable || field.isPassword) return false
            if (field.isFocused) return true
            val other = root.findFocus(Node.FOCUS_INPUT)
            if (other != null && other != field) return false
            return field.performAction(Node.ACTION_FOCUS) && field.refresh() && field.isFocused
        }
    }

    private val handler = Handler(Looper.getMainLooper())
    private val prefs by lazy { Preferences(this) }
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

    private var tappedField: Node? = null
    private val expire = Runnable {
        if (tappedField != null) Diagnostics.record(this, Event.RETURN_EXPIRED)
        tappedField = null
    }

    private fun consume(pkg: String): Node? {
        val field = tappedField
        tappedField = null
        handler.removeCallbacks(expire)
        return field?.takeIf { it.packageName == pkg }
    }

    private fun start(id: String, pkg: String, forPassword: Boolean) {
        clear()
        if (forPassword) target = id
        // Some floating editors clear focus when the new keyboard changes their height.
        ChatSend.focused(pkg)?.let { field ->
            handler.postDelayed({
                if (selected() == id && keyboard() != null) restore(field)
            }, 350)
        }
        handler.postDelayed(refresh, 350)
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent) = scheduleRefresh()

    private fun scheduleRefresh() {
        if (!handler.hasCallbacks(refresh)) handler.postDelayed(refresh, 100)
    }

    private fun returnNow(tapped: Boolean = false) {
        val field = if (tapped) rootInActiveWindow?.packageName?.let { ChatSend.focused(it.toString()) } else null
        if (tapped) {
            Diagnostics.record(this, Event.RETURN)
            if (field == null) Diagnostics.record(this, Event.LOST)
        }
        clear()
        if (selected() == voiceId) return
        if (field != null) {
            tappedField = field
            handler.postDelayed(expire, 1500)
        }
        if (!softKeyboardController.switchToInputMethod(voiceId)) {
            Diagnostics.record(this, Event.RETURN_FAILED)
            clear()
            getSystemService(android.view.inputmethod.InputMethodManager::class.java)?.showInputMethodPicker()
        }
    }

    // The preference names physical screen edges regardless of text direction.
    @android.annotation.SuppressLint("RtlHardcoded")
    private fun show(top: Int) {
        val size = (52 * resources.displayMetrics.density).toInt()
        // Inset the artwork to 46dp without shrinking the 52dp touch target.
        val inset = (3 * resources.displayMetrics.density).toInt()
        val gap = (12 * resources.displayMetrics.density).toInt() - inset
        val position = prefs.returnPosition
        val layout = WindowManager.LayoutParams(size, size,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
            PixelFormat.TRANSLUCENT).apply {
            alpha = 0.5f
            gravity = Gravity.TOP or when (position) {
                ReturnPosition.LEFT -> Gravity.LEFT
                ReturnPosition.CENTER -> Gravity.CENTER_HORIZONTAL
                ReturnPosition.RIGHT -> Gravity.RIGHT
            }
            x = if (position == ReturnPosition.CENTER) 0 else gap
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
                contentDescription = "Givoice 키보드로 돌아가기"
                setPadding(0, 0, 0, 0)
                setOnClickListener { lightTick(); returnNow(tapped = true) }
                setOnLongClickListener { clear(); dismissed = true; true }
                wm.addView(this, layout)
            }
        } else if ((existing.layoutParams as WindowManager.LayoutParams).let { it.y != layout.y || it.gravity != layout.gravity }) {
            wm.updateViewLayout(existing, layout)
        }
    }

    private fun hide() {
        button?.let { wm.removeView(it) }
        button = null
    }

    private fun clear() {
        tappedField = null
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
