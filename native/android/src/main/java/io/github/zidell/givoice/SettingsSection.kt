package io.github.zidell.givoice

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.View
import android.widget.*

internal val teal = Color.rgb(12, 104, 94)
internal val ink = Color.rgb(26, 43, 51)
internal val muted = Color.rgb(80, 98, 108)
internal val amber = Color.rgb(150, 76, 9)
internal fun Context.px(dp: Int) = (dp * resources.displayMetrics.density).toInt()

internal class SettingsSection(context: Context, name: String, open: (SettingsSection) -> Unit) :
    LinearLayout(context) {
    val body = LinearLayout(context).apply { orientation = VERTICAL }
    private val summary = TextView(context).apply { textSize = 14f }
    private val arrow = TextView(context).apply { textSize = 22f; setTextColor(teal) }
    private val header = LinearLayout(context)
    var expanded = false
        private set

    init {
        orientation = VERTICAL
        layoutParams = LayoutParams(-1, -2).apply { bottomMargin = context.px(10) }
        background = GradientDrawable().apply {
            setColor(Color.WHITE)
            cornerRadius = context.px(16).toFloat()
            setStroke(context.px(1), Color.rgb(222, 230, 232))
        }
        val pad = context.px(16)
        header.apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(pad, pad, pad, pad)
            val attrs = context.obtainStyledAttributes(intArrayOf(android.R.attr.selectableItemBackground))
            foreground = attrs.getDrawable(0)
            attrs.recycle()
            addView(LinearLayout(context).apply {
                orientation = VERTICAL
                addView(TextView(context).apply {
                    text = name
                    textSize = 18f
                    setTextColor(ink)
                    setTypeface(typeface, Typeface.BOLD)
                })
                summary.setPadding(0, context.px(4), context.px(6), 0)
                addView(summary)
            }, LayoutParams(0, -2, 1f))
            addView(arrow)
            setOnClickListener { open(this@SettingsSection) }
        }
        addView(header)
        body.setPadding(pad, 0, pad, pad)
        addView(body)
        expand(false)
    }

    fun describe(value: String, color: Int = muted) {
        summary.text = value
        summary.setTextColor(color)
    }

    fun expand(show: Boolean, onboarding: Boolean = false) {
        expanded = show
        header.visibility = if (onboarding) View.GONE else View.VISIBLE
        body.visibility = if (show) View.VISIBLE else View.GONE
        body.setPadding(body.paddingLeft, if (onboarding) context.px(12) else 0, body.paddingRight, body.paddingBottom)
        arrow.text = if (show) "−" else "+"
        header.stateDescription = if (show) "펼쳐짐" else "접힘"
    }
}

internal fun Button.saveState(changed: Boolean, action: String, idle: String) {
    isEnabled = changed
    text = if (changed) action else idle
    setTextColor(if (changed) Color.WHITE else muted)
    backgroundTintList = android.content.res.ColorStateList.valueOf(
        if (changed) teal else Color.rgb(232, 238, 239))
}

internal fun TextView.watch(change: () -> Unit) {
    addTextChangedListener(object : android.text.TextWatcher {
        override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
        override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
        override fun afterTextChanged(s: android.text.Editable?) = change()
    })
}
