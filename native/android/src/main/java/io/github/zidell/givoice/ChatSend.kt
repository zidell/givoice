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

    private fun Node.hasSendLabel(): Boolean {
        val description = contentDescription?.toString()
        if (!description.isNullOrBlank()) return matches(description)
        return className == "android.widget.Button" && matches(text?.toString())
    }

    private fun Node.sendAction() = actionList.singleOrNull { matches(it.label?.toString()) }

    private fun dispatch(node: Node, action: Int): Result {
        // A rejected action isn't proof of non-delivery. Never follow it with another send.
        return if (node.performAction(action)) Result.REQUESTED else Result.HOLD
    }

    fun click(pkg: String, original: Node, expected: String?): Result {
        ReturnService.refreshSendControls()
        val field = focused(pkg) ?: return Result.HOLD
        if (field != original || field.windowId != original.windowId) return Result.HOLD
        val box = field.bounds()
        if (box.isEmpty) return Result.HOLD
        fun ready() = field.refresh() && field.isFocused && !field.isPassword && !field.isShowingHintText &&
            !field.text.isNullOrBlank() && (expected == null || field.text.toString() == expected)
        field.sendAction()?.let { return if (ready()) dispatch(field, it.id) else Result.HOLD }

        // A composer can place its controls beside the edit field or in a toolbar just below it.
        fun inBand(rect: Rect) = rect.bottom > box.top && rect.top < box.bottom + rect.height()
        fun adjacent(rect: Rect): Boolean {
            val beside = rect.centerY() in box.top..box.bottom &&
                (rect.centerX() >= box.right || rect.centerX() <= box.left)
            val below = rect.centerY() > box.bottom && rect.top <= box.bottom + rect.height() / 2 &&
                rect.height() <= box.height() * 2 && rect.centerX() in box.left..box.right
            return beside || below
        }
        val candidates = mutableMapOf<Node, Node>()
        var budget = 64
        fun visit(node: Node, owner: Node? = null) {
            if (--budget < 0) return
            if (android.os.Build.VERSION.SDK_INT < 33 && !node.refresh()) return
            if (node.packageName != pkg || !node.isVisibleToUser ||
                node.isScrollable || node.isEditable || node.isPassword) return
            val rect = node.bounds()
            if (!inBand(rect)) return
            val button = if (node.isClickable) node else owner
            if (button != null && adjacent(button.bounds()) && (node.hasSendLabel() || node.sendAction() != null) &&
                (button == node || button.contentDescription.isNullOrBlank())) candidates[button] = node
            for (i in 0 until node.childCount) {
                if (budget <= 0) { budget = -1; return }
                node.getChild(i)?.let { visit(it, button) }
            }
        }
        var branch = field
        while (budget-- > 0) {
            val parent = branch.parent ?: break
            if (!parent.refresh() || parent.packageName != pkg) break
            if (parent.isScrollable) {
                // A growing editor may get its own scroll viewport. Never cross a chat history.
                val viewport = parent.bounds()
                if (parent.childCount != 1 || parent.getChild(0) != branch ||
                    parent.className != "android.widget.ScrollView" ||
                    viewport.isEmpty || !box.contains(viewport)) break
            }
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
        val (target, label) = candidates.entries.singleOrNull() ?: return Result.HOLD
        if (!target.refresh() || !target.isEnabled || !target.isClickable || !target.isVisibleToUser ||
            !label.refresh() || !label.isVisibleToUser || (!label.hasSendLabel() && label.sendAction() == null) ||
            !adjacent(target.bounds()) || focused(pkg) != field || !ready() || field.bounds() != box)
            return Result.HOLD
        return dispatch(target, target.sendAction()?.id ?: Node.ACTION_CLICK)
    }
}
