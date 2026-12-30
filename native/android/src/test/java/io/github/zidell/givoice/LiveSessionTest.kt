package io.github.zidell.givoice

import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assume.assumeNotNull
import org.junit.Test
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList

class LiveSessionTest {
    @Test fun previewDefersOnlySeparateFinalFillers() {
        assertEquals("잘했어", livePreview("잘했어 네. ..."))
        assertEquals("네 맞아", livePreview("네 맞아"))
        assertEquals("맞네.", livePreview("맞네."))
        assertEquals("", livePreview("음…"))
    }

    @Test fun onlyAShortTimedWordInTrailingSilenceIsOmitted() {
        val event = JSONObject("""{"text":"응.","words":[{"text":"응","type":"word","start":10.48,"end":10.50}]}""")
        assertEquals(true, silentFiller("응.", event, 9.02, 10.52))
        assertEquals(false, silentFiller("응.", event, 10.51, 10.52))
        assertEquals(false, silentFiller("나의 대답은? 응.", event, 9.02, 10.52))
        assertEquals(false, silentFiller("응.", JSONObject(), 9.02, 10.52))
        val empty = JSONObject("""{"text":"네.","words":[]}""")
        assertEquals(true, silentFiller("네.", empty, 6.604, 7.8))
        assertEquals(false, silentFiller("네.", empty, 0.0, 7.8))
        for ((end, expected) in listOf(8.15 to true, 8.151 to false, 8.18 to false)) {
            val timed = JSONObject("""{"text":"응.","words":[{"text":"응","type":"word","start":8.0,"end":$end}]}""")
            assertEquals(expected, silentFiller("응.", timed, 7.74, 9.06))
        }
    }

    private val words = Vocabulary("", "")
    private fun tone(samples: Int) = ShortArray(samples) { if (it % 40 < 20) 6000 else -6000 }

    private fun session(partials: MutableList<String>) =
        LiveSession(Provider.ElevenLabs, ModelChoice("scribe_v3_live"), words) { text, _ -> partials.add(text) }

    @Test fun transcriptDropsEchoesFillersAndCutOffGuesses() {
        val transcript = Transcript()
        transcript.hear("네")
        assertEquals("", transcript.display())
        transcript.hear("오늘 날씨가 정말 좋습니다")
        transcript.hear("오늘")
        assertEquals("오늘 날씨가 정말 좋습니다", transcript.display())
        transcript.commit("오늘 날씨가 정말 좋습니다.")
        transcript.hear("좋습니다")
        assertEquals("오늘 날씨가 정말 좋습니다.", transcript.display())
        transcript.hear("산책 갈까요")
        assertEquals("오늘 날씨가 정말 좋습니다. 산책 갈까요", transcript.display())
    }

    @Test fun turnsSettleInCommitOrder() {
        val transcript = Transcript()
        transcript.turn("a")
        transcript.turn("b")
        transcript.done("b", "둘")
        assertEquals("", transcript.stable)
        transcript.done("a", "하나")
        assertEquals("하나 둘", transcript.stable)
    }

    @Test fun streamsAudioAndReturnsTheWholeText() {
        val server = MockWebServer()
        server.enqueue(MockResponse().withWebSocketUpgrade(object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                webSocket.send("""{"message_type":"session_started"}""")
            }
            override fun onMessage(webSocket: WebSocket, text: String) {
                if (JSONObject(text).getBoolean("commit"))
                    webSocket.send("""{"message_type":"committed_transcript","text":"안녕하세요."}""")
                else webSocket.send("""{"message_type":"partial_transcript","text":"안녕하"}""")
            }
        }))
        server.start()
        val partials = CopyOnWriteArrayList<String>()
        val live = session(partials)
        live.connect(Request.Builder().url(server.url("/")).build())
        repeat(5) { live.push(ShortArray(1600), 1600) }
        repeat(10) { live.push(tone(1600), 1600) }
        Thread.sleep(500)
        live.finish()
        assertEquals("안녕하세요.", live.await({ false }))
        assertEquals("...", partials.first())
        assertEquals("안녕하세요. ...", partials.last())
        server.shutdown()
    }

    @Test fun aRefusedConnectionFallsBack() {
        val server = MockWebServer()
        server.enqueue(MockResponse().setResponseCode(401))
        server.start()
        val live = session(mutableListOf())
        live.connect(Request.Builder().url(server.url("/")).build())
        live.push(tone(1600), 1600)
        live.finish()
        assertNull(live.await({ false }))
        server.shutdown()
    }

    /** Real service check: GV_LIVE_KEY, GV_LIVE_MODEL, GV_LIVE_WAV (16 kHz mono PCM16). */
    @Test fun liveService() {
        val key = System.getenv("GV_LIVE_KEY")
        assumeNotNull(key)
        val provider = if (key!!.startsWith("sk_")) Provider.ElevenLabs else Provider.OpenAI
        val model = System.getenv("GV_LIVE_MODEL") ?: provider.liveModels().first()
        val wav = File(System.getenv("GV_LIVE_WAV")!!).readBytes().drop(44).toByteArray()
        val live = LiveSession(provider, ModelChoice(model), words) { text, _ -> println("partial: $text") }
        live.start(key)
        val silence = ByteArray(32000)
        (wav + silence).asList().chunked(3200).forEach { block ->
            val pcm = ShortArray(block.size / 2) {
                ((block[it * 2].toInt() and 255) or (block[it * 2 + 1].toInt() shl 8)).toShort()
            }
            live.push(pcm, pcm.size)
            Thread.sleep(100)
        }
        live.finish()
        println("result: " + live.await({ false }))
    }
}
