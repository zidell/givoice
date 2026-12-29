package io.github.zidell.givoice

import okhttp3.*
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.net.InetAddress
import java.util.Base64
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

class LiveSessionTest {
    @Test fun terminalOnlyWritesConfirmedSegmentsOnce() {
        val draft = LiveDraft()
        var value = ""
        val append = { remove: Int, text: String, _: Boolean ->
            assertEquals(0, remove)
            value += text
            true
        }
        assertTrue(draft.update("어제 사과를 먹고", false, false, append))
        assertTrue(draft.update("오늘 사과를 먹고 다시", false, false, append))
        assertEquals("", value)
        repeat(7) {
            assertTrue(draft.update("오늘 사과를", true, false, append))
            assertTrue(draft.update("오늘 사과를 사과를", false, false, append))
        }
        assertEquals("오늘 사과를", value)
        assertTrue(draft.update("오늘 사과를 먹고 다시", true, false, append))
        assertEquals("오늘 사과를 먹고 다시", value)
        assertFalse(draft.review)
    }

    @Test fun correctedWordsDoNotRestoreDeletedText() {
        val words = Vocabulary("", "지보이스 => Givoice\n전체 ==> /all")
        assertEquals("전체", words.applyTo("전체", Provider.OpenAI, false))
        assertEquals("/all", words.applyTo("전체", Provider.OpenAI))
        var value = ""
        val draft = LiveDraft()
        fun update(text: String, final: Boolean = false) {
            val next = words.applyTo(text, Provider.OpenAI, final)
            assertTrue(draft.update(next, final, true) { remove, append, _ ->
                value = value.dropLast(remove) + append
                true
            })
        }
        update("지보")
        update("지보이스")
        assertEquals("Givoice", value)
        draft.userEdit()
        value = value.dropLast(2)
        update("지보이스 전사")
        update("지보이스 전사", true)
        assertEquals("Givoi 전사", value)
    }

    @Test fun terminalWritesOnlyCompleteWordsAndNeverDeletesBlindly() {
        val draft = LiveDraft()
        var value = ""
        val append = { remove: Int, text: String, _: Boolean ->
            assertEquals(0, remove)
            value += text
            true
        }
        assertTrue(draft.update("오늘 날", false, false, append))
        assertEquals("", value)
        assertTrue(draft.update("오늘 날씨", true, false, append))
        assertEquals("오늘 날씨", value)
        assertFalse(draft.update("내일 날씨", true, false, append))
    }

    @Test fun liveModelsStreamAndCommitOnce() {
        assertTrue(Provider.Groq.liveModels().isEmpty())
        for (provider in listOf(Provider.OpenAI, Provider.ElevenLabs)) {
            for (id in provider.liveModels()) exchange(provider, id)
        }
    }

    private fun exchange(provider: Provider, id: String) {
        val openAI = provider == Provider.OpenAI
        val messages = LinkedBlockingQueue<JSONObject>()
        val results = LinkedBlockingQueue<String>()
        val sockets = LinkedBlockingQueue<WebSocket>()
        val session = LiveSession(provider, ModelChoice(id), Vocabulary("", "")) { text, confirmed -> results.add(if (confirmed) "confirmed $text" else text) }
        val server = MockWebServer()
        server.start(InetAddress.getLoopbackAddress(), 0)
        server.enqueue(MockResponse().withWebSocketUpgrade(object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) { sockets.add(webSocket) }
            override fun onMessage(webSocket: WebSocket, text: String) { messages.add(JSONObject(text)) }
            override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
                webSocket.close(1000, null)
            }
        }))
        fun next() = checkNotNull(messages.poll(4, TimeUnit.SECONDS))
        try {
            session.connect(Request.Builder().url(server.url("/")).build())
            val socket = checkNotNull(sockets.poll(4, TimeUnit.SECONDS))
            session.push(ShortArray(3200) { it.toShort() }, 3200)
            if (openAI) {
                val input = next().getJSONObject("session").getJSONObject("audio").getJSONObject("input")
                assertEquals(id, input.getJSONObject("transcription").getString("model"))
                assertEquals(24000, input.getJSONObject("format").getInt("rate"))
                assertTrue(input.isNull("turn_detection"))
                socket.send("""{"type":"session.updated"}""")
            } else socket.send("""{"message_type":"session_started"}""")
            val audio = next().getString(if (openAI) "audio" else "audio_base_64")
            assertEquals(if (openAI) 4800 else 3200, Base64.getDecoder().decode(audio).size)
            if (openAI) {
                socket.send("""{"type":"conversation.item.input_audio_transcription.delta","delta":"안"}""")
                socket.send("""{"type":"conversation.item.input_audio_transcription.delta","delta":"녕"}""")
            } else {
                socket.send("""{"message_type":"partial_transcript","text":"안"}""")
                socket.send("""{"message_type":"partial_transcript","text":"안녕"}""")
            }
            assertEquals("안", results.poll(4, TimeUnit.SECONDS))
            assertEquals("안녕", results.poll(4, TimeUnit.SECONDS))
            if (!openAI) {
                // Advance to 24 s with a delayed checkpoint reply, then stop.
                repeat(239) {
                    session.push(ShortArray(1600) { 2048 }, 1600)
                    assertEquals(it == 238, next().getBoolean("commit"))
                }
                session.push(ShortArray(1600), 1600)
                assertFalse(next().getBoolean("commit"))
            }
            session.finish()
            if (openAI) {
                assertEquals("input_audio_buffer.append", next().getString("type"))
                assertEquals("input_audio_buffer.commit", next().getString("type"))
                socket.send("""{"type":"conversation.item.input_audio_transcription.completed","transcript":"안녕!"}""")
            } else {
                assertTrue(next().getBoolean("commit"))
                socket.send("""{"message_type":"committed_transcript","text":"앞부분"}""")
                assertEquals("confirmed 앞부분", results.poll(4, TimeUnit.SECONDS))
                assertFalse(session.result.isDone)
                socket.send("""{"message_type":"committed_transcript","text":"안녕!"}""")
            }
            assertEquals(if (openAI) "안녕!" else "앞부분 안녕!", session.result.get(4, TimeUnit.SECONDS))
            assertTrue(messages.isEmpty())
        } finally {
            session.cancel()
            server.shutdown()
        }
    }
}
