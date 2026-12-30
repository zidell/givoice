package io.github.zidell.givoice

import android.view.inputmethod.InputConnection

private val spaces = Regex("\\s+")
private fun words(text: String) = text.split(spaces).filter { it.isNotEmpty() }

/**
 * Realtime text of one recording, shown in the field as composing text so the
 * editor replaces it in place. Once the user edits it, or the app takes it away
 * (its send button), what was there is left alone and later words start anew.
 */
internal class LiveDraft(var input: InputConnection, val session: LiveSession,
                         private val mode: String = "auto", rawEditor: Boolean = false) {
    var bubble = mode == "bubble" || (mode == "auto" && rawEditor)
        private set
    private var checked = false
    val awaitingCheck get() = mode == "auto" && !checked && !attached && !bubble && shown.isNotEmpty() && sentWords == 0

    // Check only our first composition. A later disappearance can be a send.
    fun verify(expected: String) {
        if (!awaitingCheck || shown != expected) return
        checked = true
        val before = input.getTextBeforeCursor(expected.length, 0)?.toString()
        if (before != expected) bubble = true
    }

    private var prefix: String? = null
    private var target = ""
    /** Words already gone from the field, never to be written again. */
    private var sentWords = 0
    /** The user typed or deleted while this recording's text was in the field. */
    var edited = false
        private set
    /** Newest transcript, kept while an earlier result still owns the field. */
    var latest = ""
    var confirmed = ""
    /** The editor has reported our composing region at least once. */
    var attached = false
    /** The text currently being composed. */
    var shown = ""
        private set
    val wrote get() = prefix != null || sentWords > 0

    /** What of the whole utterance still belongs in the field. */
    fun remaining(text: String): String =
        if (sentWords == 0) text else words(text).drop(sentWords).joinToString(" ")

    fun show(text: String) {
        val current = remaining(text)
        if (bubble || current.isEmpty() || current == target) return
        val space = prefix ?: spacedText(input.getTextBeforeCursor(1, 0), current).removeSuffix(current)
        val next = space + current
        if (!input.setComposingText(next, 1)) {
            if (mode == "auto") bubble = true
            return
        }
        target = current
        prefix = space
        shown = next
    }

    fun userEdit() {
        if (prefix == null) return
        input.finishComposingText()
        edited = true
        sent()
    }

    /** The field lost what was written: leave it gone and continue after it. */
    fun sent() {
        sentWords += words(target).size
        prefix = null
        target = ""
        shown = ""
        attached = false
    }

    /** Replaces the composing text with the final result. */
    fun commit(text: String): Boolean {
        val current = remaining(text)
        if (current.isEmpty()) return true
        val space = prefix ?: spacedText(input.getTextBeforeCursor(1, 0), current).removeSuffix(current)
        return input.commitText(space + current, 1)
    }

    fun erase() {
        if (prefix != null) {
            input.setComposingText("", 1)
            input.finishComposingText()
        }
    }
}
