package io.github.zidell.givoice

import android.graphics.Rect
import android.view.accessibility.AccessibilityNodeInfo as Node

internal object ChatSend {
    enum class Result { NO_BUTTON, HOLD, REQUESTED }

    private val labels = setOf("전송", "보내기", "메시지 보내기", "메시지 전송", "send", "send message")
    fun matches(label: String?) = label?.trim()?.lowercase() in labels

    private fun Node.bounds() = Rect().also { getBoundsInScreen(it) }

    fun focused(pkg: String): Node? {
        val root = ReturnService.activeRoot() ?: return null
        if (!root.refresh() || root.packageName != pkg) return null
        return root.findFocus(Node.FOCUS_INPUT)?.takeIf {
            it.refresh() && it.packageName == pkg && it.isEditable && it.isFocused &&
                it.isVisibleToUser && it.isEnabled && !it.isPassword
        }
    }

    private fun Node.isSendControl(): Boolean {
        if (!isClickable || !isVisibleToUser || isEditable || isPassword) return false
        val description = contentDescription?.toString()
        if (!description.isNullOrBlank()) return matches(description)
        return className == "android.widget.Button" && matches(text?.toString())
    }

    // Layout-only parents may be flattened. Inspect siblings on the editor row only.
    fun click(pkg: String, original: Node, expected: String?): Result {
        val field = focused(pkg) ?: return Result.HOLD
        if (field != original || field.windowId != original.windowId) return Result.HOLD
        val box = field.bounds()
        if (box.isEmpty) return Result.HOLD
        fun adjacent(rect: Rect) = rect.centerY() in box.top..box.bottom &&
            (rect.centerX() >= box.right || rect.centerX() <= box.left)
        val candidates = mutableSetOf<Node>()
        var budget = 48
        fun visit(node: Node) {
            if (--budget < 0 || node.packageName != pkg || !node.isVisibleToUser ||
                node.isScrollable || node.isEditable || node.isPassword) return
            val rect = node.bounds()
            if (rect.bottom <= box.top || rect.top >= box.bottom) return
            if (adjacent(rect) && node.isSendControl()) candidates.add(node)
            for (i in 0 until node.childCount) {
                if (budget <= 0) { budget = -1; return }
                node.getChild(i)?.let(::visit)
            }
        }
        var branch = field
        while (budget-- > 0) {
            val parent = branch.parent ?: break
            if (parent.isScrollable || parent.packageName != pkg) break
            for (i in 0 until parent.childCount) {
                if (budget <= 0) return Result.HOLD
                val sibling = parent.getChild(i) ?: continue
                if (sibling != branch) visit(sibling)
            }
            if (parent.bounds().height() > box.height() * 3) break
            branch = parent
        }
        if (budget < 0) return Result.HOLD
        if (candidates.isEmpty()) return Result.NO_BUTTON
        val target = candidates.singleOrNull() ?: return Result.HOLD
        if (!target.refresh() || !target.isEnabled || !target.isSendControl() ||
            !adjacent(target.bounds()) || focused(pkg) != field || !field.refresh() ||
            field.bounds() != box || field.isShowingHintText || field.text.isNullOrBlank() ||
            (expected != null && field.text.toString() != expected)) return Result.HOLD
        // A failed click is not proof of non-delivery. Never follow it with Enter.
        return if (target.performAction(Node.ACTION_CLICK)) Result.REQUESTED else Result.HOLD
    }
}
