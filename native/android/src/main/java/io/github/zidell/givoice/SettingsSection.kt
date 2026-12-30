package io.github.zidell.givoice

import android.content.Context
import android.graphics.Color
import android.view.LayoutInflater
import android.view.ViewGroup
import android.view.View
import android.widget.*

internal val teal = Color.rgb(20, 152, 132)
internal val ink = Color.rgb(26, 43, 51)
internal val muted = Color.rgb(80, 98, 108)
internal val amber = Color.rgb(150, 76, 9)
internal fun Context.px(dp: Int) = (dp * resources.displayMetrics.density).toInt()

internal class SettingsSection(context: Context, val name: String, private val changed: () -> Unit) {
    val body = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    var summary = ""
        private set
    var color = muted
        private set

    fun describe(value: String, color: Int = muted) {
        if (summary == value && this.color == color) return
        summary = value
        this.color = color
        changed()
    }
}

internal class SettingsMenu(private val pages: List<SettingsSection>) : BaseAdapter() {
    override fun getCount() = pages.size
    override fun getItem(position: Int) = pages[position]
    override fun getItemId(position: Int) = position.toLong()
    override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
        val row = convertView ?: LinearLayout(parent.context).apply {
            gravity = android.view.Gravity.CENTER_VERTICAL
            val labels = LayoutInflater.from(context).inflate(android.R.layout.simple_list_item_2, this, false)
            labels.setPadding(0, 0, context.px(12), 0)
            addView(labels, LinearLayout.LayoutParams(0, -2, 1f))
            addView(ImageView(context).apply {
                setImageResource(R.drawable.chevron_right)
                importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            })
        }
        val page = getItem(position)
        val pad = parent.context.px(20)
        val vertical = parent.context.px(18)
        row.setPadding(pad, vertical, pad, vertical)
        row.minimumHeight = parent.context.px(76)
        row.findViewById<TextView>(android.R.id.text1).apply {
            text = page.name
            textSize = 18f
            setTextColor(ink)
        }
        row.findViewById<TextView>(android.R.id.text2).apply {
            text = page.summary
            textSize = 14f
            setTextColor(page.color)
            setSingleLine(false)
        }
        return row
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
