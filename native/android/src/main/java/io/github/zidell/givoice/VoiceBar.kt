package io.github.zidell.givoice

import android.content.Context
import android.graphics.Color
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout

internal enum class BarKey(val title: String, val glyph: String = "", val icon: Int = 0) {
    KEYBOARD("일반 키보드", "⌨"), DELETE("지우기", "⌫"),
    ENTER("엔터", icon = R.drawable.enter_key), SETTINGS("설정", "⚙"),
    CANCEL("녹음 취소", icon = R.drawable.cancel_key),
    SEND("전송하고 녹음 계속", icon = R.drawable.send_key), SPACE("스페이스", icon = R.drawable.space_key), EMPTY("빈칸")
}

internal enum class BarMode(val key: String, val defaults: List<BarKey>) {
    IDLE("idle_keys", listOf(BarKey.KEYBOARD, BarKey.DELETE, BarKey.ENTER, BarKey.SETTINGS)),
    RECORDING("recording_keys", listOf(BarKey.SPACE, BarKey.DELETE, BarKey.SEND, BarKey.CANCEL));

    fun decode(raw: String?): List<BarKey> {
        val saved = raw?.split(',') ?: return defaults
        if (saved.sorted() != defaults.map { it.name }.sorted()) return defaults
        return saved.map { BarKey.valueOf(it) }
    }

    fun read(prefs: Preferences) = decode(prefs.data.getString(key, null))
}

internal fun Button.showKey(key: BarKey) {
    text = key.glyph
    contentDescription = key.title
    setBackgroundResource(key.icon)
}

// Keep the same center view and touch target when recording begins on ACTION_DOWN.
internal class VoiceBar(context: Context) : LinearLayout(context) {
    val mic = RecordButton(context)
    val slots = List(4) { FrameLayout(context) }
    private var arrangement: List<BarKey>? = null

    init {
        layoutDirection = LAYOUT_DIRECTION_LTR
        isBaselineAligned = false
        setBackgroundColor(Color.rgb(26, 32, 43))
        val gap = context.px(6)
        val vertical = context.px(12)
        setPadding(gap, vertical, gap, vertical)
        slots.forEachIndexed { i, slot ->
            if (i == 2) addView(mic, LayoutParams(0, context.px(52), 3f).apply {
                setMargins(gap, 0, gap, 0)
            })
            addView(slot, LayoutParams(0, context.px(52), 1f))
        }
    }

    fun arrange(order: List<BarKey>, controls: Map<BarKey, Button>) {
        if (arrangement == order) return
        slots.forEach { it.removeAllViews() }
        order.forEachIndexed { i, key ->
            controls[key]?.let { slots[i].addView(it, -1, -1) }
        }
        arrangement = order
    }
}
