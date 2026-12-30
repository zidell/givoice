package io.github.zidell.givoice

import android.view.inputmethod.InputConnection
import org.junit.Assert.assertEquals
import org.junit.Test
import java.lang.reflect.Proxy

class LiveDraftTest {
    @Test fun rejectedOrIgnoredCompositionUsesBubbleAndCommitsOnce() {
        for (accepted in listOf(false, true)) {
            val field = Field("앞", ignore = true, accepted = accepted)
            val draft = LiveDraft(field.connection, draft(field).session, "auto")
            draft.show("초안")
            draft.verify(draft.shown)
            assertEquals(true, draft.bubble)
            draft.show("계속")
            assertEquals("앞", field.text)
            draft.commit("최종")
            assertEquals("앞 최종", field.text)
        }
    }

    @Test fun defaultSkipsUnsupportedEditorsWithoutShowingBubble() {
        for (accepted in listOf(false, true)) {
            val field = Field("앞", ignore = true, accepted = accepted)
            val draft = draft(field)
            draft.show("초안")
            draft.verify(draft.shown)
            assertEquals(false, draft.canCompose)
            assertEquals(false, draft.bubble)
            draft.commit("결과")
            assertEquals("앞 결과", field.text)
        }
    }

    @Test fun rawEditorsNeverReceiveDrafts() {
        for (mode in listOf("direct", "auto", "bubble")) {
            val field = Field("")
            val draft = LiveDraft(field.connection, draft(field).session, mode, rawEditor = true)
            draft.show("초안")
            assertEquals("", field.text)
            assertEquals(mode != "direct", draft.bubble)
            draft.commit("결과")
            assertEquals("결과", field.text)
        }
    }

    @Test fun bubbleDoesNotComposeOrEraseOtherText() {
        val field = Field("앞")
        val draft = LiveDraft(field.connection, draft(field).session, "bubble")
        draft.show("초안")
        draft.erase()
        assertEquals("앞", field.text)
        draft.commit("최종")
        assertEquals("앞 최종", field.text)
    }

    @Test fun revisesInPlaceAndCommitsOnce() {
        val field = Field("메모:")
        val draft = draft(field)
        draft.show("오늘 날씨가 조")
        draft.show("오늘 날씨가 좋아요")
        assertEquals("메모: 오늘 날씨가 좋아요", field.text)
        draft.commit("오늘 날씨가 좋아요.")
        assertEquals("메모: 오늘 날씨가 좋아요.", field.text)
    }

    @Test fun keepsWhatTheUserDeletedFrom() {
        val field = Field("")
        val draft = draft(field)
        draft.show("하나 둘")
        draft.userEdit()
        field.committed = field.committed.dropLast(1)
        draft.show("하나 둘 셋")
        assertEquals("하나 셋", field.text)
        draft.commit("하나 둘 셋.")
        assertEquals("하나 셋.", field.text)
    }

    @Test fun continuesAfterTheUserSentTheText() {
        val field = Field("")
        val draft = draft(field)
        draft.show("안녕하세요 먼저 보낼게요")
        field.composing = "" // The app cleared its field.
        draft.sent()
        draft.show("안녕하세요. 먼저 보낼게요.")
        assertEquals("", field.text)
        draft.show("안녕하세요. 먼저 보낼게요. 다음 말")
        assertEquals("다음 말", field.text)
        draft.commit("안녕하세요. 먼저 보낼게요. 다음 말입니다.")
        assertEquals("다음 말입니다.", field.text)
    }

    @Test fun cancelRemovesTheComposingText() {
        val field = Field("앞")
        val draft = draft(field)
        draft.show("말")
        draft.erase()
        assertEquals("앞", field.text)
    }

    private fun draft(field: Field) = LiveDraft(field.connection,
        LiveSession(Provider.ElevenLabs, ModelChoice("scribe_v3_live"), Vocabulary("", "")) { _, _ -> })

    /** An editor with a caret at the end: committed text plus the composing region. */
    private class Field(var committed: String, ignore: Boolean = false, accepted: Boolean = true) {
        var composing = ""
        val text get() = committed + composing
        val connection = Proxy.newProxyInstance(InputConnection::class.java.classLoader,
            arrayOf(InputConnection::class.java)) { _, method, args ->
            when (method.name) {
                "getTextBeforeCursor" -> text.takeLast(args!![0] as Int)
                "setComposingText" -> { if (!ignore) composing = args!![0].toString(); accepted }
                "finishComposingText" -> { committed += composing; composing = ""; true }
                "commitText" -> { committed += args!![0].toString(); composing = ""; true }
                else -> true
            }
        } as InputConnection
    }
}
