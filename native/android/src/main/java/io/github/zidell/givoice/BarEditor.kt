package io.github.zidell.givoice

import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.MotionEvent
import android.view.ViewConfiguration
import android.widget.Button
import android.widget.LinearLayout
import kotlin.math.abs

internal class BarEditor(parent: LinearLayout, private val prefs: Preferences, private val mode: BarMode) {
    private val context = parent.context
    private val bar = VoiceBar(context)
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private var order = mode.read(prefs)
    private var selected = -1
    private var target = -1
    private val buttons = bar.slots.mapIndexed { index, slot ->
        Button(context).apply {
            setPadding(0, 0, 0, 0)
            setTextColor(Color.WHITE)
            textSize = 18f
            setOnClickListener {
                when {
                    selected >= 0 -> swap(selected, index)
                    order[index] != BarKey.EMPTY -> {
                        selected = index
                        highlight()
                    }
                }
            }
            slot.addView(this, -1, -1)
        }
    }

    // Taps also invoke performClick, including the two-tap alternative to dragging.
    @android.annotation.SuppressLint("ClickableViewAccessibility")
    private fun bindDrag() {
        buttons.forEachIndexed { index, button ->
            var start = 0f
            var origin = 0f
            var dragging = false
            fun destination(rawX: Float): Int {
                val x = rawX - origin
                return bar.slots.indexOfFirst { x >= it.left && x < it.right }
            }
            button.setOnTouchListener { view, event ->
                val slot = bar.slots[index]
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        start = event.rawX
                        origin = start - event.x - slot.left
                        dragging = false
                    }
                    MotionEvent.ACTION_MOVE -> {
                        val delta = event.rawX - start
                        if (!dragging && abs(delta) > slop && order[index] != BarKey.EMPTY) {
                            bar.requestDisallowInterceptTouchEvent(true)
                            dragging = true
                            selected = -1
                            slot.translationZ = context.px(6).toFloat()
                            view.lightTick()
                        }
                        if (dragging) {
                            slot.translationX = delta
                            val next = destination(event.rawX)
                            if (target != next) {
                                target = next
                                highlight()
                            }
                        }
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        val drop = destination(event.rawX)
                        target = -1
                        slot.translationX = 0f
                        slot.translationZ = 0f
                        if (event.actionMasked == MotionEvent.ACTION_UP && !dragging) view.performClick()
                        else if (event.actionMasked == MotionEvent.ACTION_UP && drop >= 0 && event.y in 0f..view.height.toFloat())
                            swap(index, drop)
                        else highlight()
                        dragging = false
                    }
                }
                true
            }
        }
    }

    init {
        val recording = mode == BarMode.RECORDING
        bar.mic.apply {
            textSize = 18f
            setTextColor(Color.WHITE)
            reset()
            style(recording)
            if (recording) sample(doubleArrayOf(.25, .6, .85, .45, .2)) else text = "●  녹음"
            contentDescription = "녹음 버튼 위치 고정"
            isClickable = false
        }
        bindDrag()
        parent.addView(bar)
        render()
    }

    private fun swap(from: Int, to: Int) {
        if (from != to) {
            order = order.toMutableList().apply { java.util.Collections.swap(this, from, to) }
            prefs.data.edit().putString(mode.key, order.joinToString(",") { it.name }).apply()
            bar.lightTick()
        }
        render()
    }

    fun reset() {
        prefs.data.edit().remove(mode.key).apply()
        order = mode.defaults
        render()
    }

    private fun render() {
        selected = -1
        buttons.forEachIndexed { i, button ->
            button.showKey(order[i])
            button.contentDescription = "${order[i].title}, ${i + 1}번 자리"
        }
        highlight()
    }

    private fun highlight() {
        bar.slots.forEachIndexed { i, slot ->
            buttons[i].isSelected = i == selected
            slot.background = when {
                i == selected || i == target -> GradientDrawable().apply {
                    cornerRadius = context.px(10).toFloat()
                    setColor(Color.rgb(18, 121, 112))
                }
                order[i] == BarKey.EMPTY -> GradientDrawable().apply {
                    cornerRadius = context.px(10).toFloat()
                    setStroke(context.px(1), Color.GRAY, context.px(4).toFloat(), context.px(3).toFloat())
                }
                else -> null
            }
        }
    }
}
