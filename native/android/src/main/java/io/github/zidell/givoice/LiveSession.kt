package io.github.zidell.givoice

import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString.Companion.toByteString
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.URLEncoder
import java.util.concurrent.TimeUnit
import kotlin.math.sqrt

internal fun Provider.liveModels(): List<String> = when (this) {
    Provider.OpenAI -> listOf("gpt-live-transcribe")
    Provider.ElevenLabs -> listOf("scribe_v3_live", "scribe_v2_realtime")
    Provider.Groq -> emptyList()
}

// Sends the same recording as a file when the realtime connection fails.
internal fun Provider.fallbackModel() = ModelChoice(
    if (this == Provider.OpenAI) "gpt-4o-mini-transcribe" else "scribe_v3")

private const val RATE = 16000
/** 100 ms of 16 kHz mono PCM16. */
private const val PACKET = 3200
private const val PAUSE_PACKETS = 10
private const val LISTEN_PACKETS = 20
private const val SETTLE_MS = 500L

internal fun livePreview(text: String) = text.removeSuffix("...").trimEnd()

private fun letters(text: String) = text.filter { it.isLetterOrDigit() }
// Match the final Scribe word to the original 20 ms speech frames.
internal fun checkedText(text: String, event: JSONObject?, speech: ByteArray): String {
    val words = event?.optJSONArray("words") ?: return text
    val segment = event.optString("text").trim()
    if (segment.isEmpty() || !text.endsWith(segment)) return text
    val tail = segment.takeLastWhile { !it.isWhitespace() }
    val token = letters(tail)
    if (token.isEmpty()) return text
    val before = text.dropLast(tail.length).trimEnd()
    val entries = (0 until words.length()).mapNotNull { words.optJSONObject(it) }
    val word = entries.lastOrNull { it.optString("type") == "word" } ?: return before
    if (letters(word.optString("text")) != token) {
        val aligned = entries.joinToString("") { it.optString("text") }
        return if (letters(aligned) == letters(segment.dropLast(tail.length))) before else text
    }
    val start = word.optDouble("start")
    val end = word.optDouble("end")
    if (!start.isFinite() || !end.isFinite() || start < 0 || end <= start) return before
    if (speech.isEmpty() || end * 50 > speech.size + 1e-8) return text
    val from = (start * 50).toInt()
    val to = minOf(kotlin.math.ceil(end * 50).toInt(), speech.size)
    return if ((from until to).any { speech[it].toInt() != 0 }) text else before
}
private fun joined(a: String, b: String): String {
    val next = b.trim()
    return if (next.isEmpty()) a else if (a.isEmpty()) next else "$a $next"
}

/** Tells speech from the room's noise; the same detector as the desktop apps. */
internal class Voice {
    private var floor = 0.0
    private var loudRun = 0
    private var quiet = 0
    var fresh = false
        private set
    var bytes = 0
        private set

    fun feed(pcm: ByteArray, offset: Int, length: Int) {
        val samples = length / 2
        if (samples == 0) return
        var sum = 0.0
        for (i in offset until offset + samples * 2 step 2) {
            val x = ((pcm[i].toInt() and 255) or (pcm[i + 1].toInt() shl 8)).toDouble()
            sum += x * x
        }
        val level = sqrt(sum / samples)
        floor = if (bytes == 0 && floor == 0.0) level else minOf(level, maxOf(floor, 20.0) * 1.005)
        bytes += length
        if (level > maxOf(floor * 2, 150.0)) {
            // A single loud packet is a click, not a word.
            if (++loudRun >= 2) {
                quiet = 0
                fresh = true
            }
        } else {
            loudRun = 0
            quiet++
        }
    }

    val paused get() = fresh && quiet >= PAUSE_PACKETS
    val listening get() = fresh && quiet < LISTEN_PACKETS

    /** A segment ended. Speech that has already resumed stays pending. */
    fun committed() {
        if (quiet >= PAUSE_PACKETS * 4 / 5) fresh = false
        bytes = 0
    }
}

/** Turns service events into the text shown while recording. */
internal class Transcript {
    private class Item(val id: String) {
        val delta = StringBuilder()
        var done: String? = null
    }

    var stable = ""
        private set
    var interim = ""
        private set
    private val items = mutableListOf<Item>()
    var settled = 0
        private set
    private var echo = ""

    // Scribe re-sends the last words of a committed segment as new interim text.
    fun hear(partial: String) {
        val heard = letters(partial)
        val tail = echo.takeLast(heard.length + 6)
        val shown = letters(interim).length
        // Long segments alternate with cut-off guesses; keep the fuller one.
        if (heard.length + 6 < shown) return
        interim = ""
        if (heard.isNotEmpty() && !tail.contains(heard)) {
            echo = ""
            interim = partial.trim()
        }
    }

    fun commit(text: String) {
        stable = joined(stable, text)
        if (letters(text).isNotEmpty()) echo = letters(text)
        interim = ""
    }

    private fun item(id: String) = items.firstOrNull { it.id == id } ?: Item(id).also(items::add)
    fun turn(id: String) { item(id) }
    fun delta(id: String, text: String) { item(id).delta.append(text) }

    fun done(id: String, text: String) {
        item(id).done = text
        while (true) {
            val text2 = items.getOrNull(settled)?.done ?: return
            stable = joined(stable, text2)
            settled++
        }
    }

    val pending get() = interim.isNotEmpty() ||
        items.drop(settled).any { it.done != null || it.delta.isNotEmpty() }

    fun display(): String = joined(items.drop(settled).fold(stable) { text, item ->
        joined(text, item.done ?: item.delta.toString())
    }, interim)
}

internal class LiveSession(
    private val provider: Provider, private val model: ModelChoice, private val words: Vocabulary,
    private val partial: (String, String) -> Unit
) : WebSocketListener() {
    companion object {
        private val client = OkHttpClient.Builder().followRedirects(false)
            .retryOnConnectionFailure(false).pingInterval(15, TimeUnit.SECONDS).build()

        fun url(model: String, words: Vocabulary, noVerbatim: Boolean = false): String {
            val url = StringBuilder("wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id=$model" +
                "&audio_format=pcm_16000&commit_strategy=vad&vad_silence_threshold_secs=1.0&language_code=ko&no_verbatim=$noVerbatim&include_timestamps=true")
            // Realtime limits: 100 terms and 1000 characters in total.
            var total = 0
            for (word in words.terms.filter { '<' !in it && '>' !in it }.take(100)) {
                total += word.length
                if (total > 1000) break
                url.append("&keyterms=").append(URLEncoder.encode(word, "UTF-8").replace("+", "%20"))
            }
            return url.toString()
        }
    }

    private val openAI = provider == Provider.OpenAI
    private val pending = ByteArrayOutputStream()
    private val heard = ByteArrayOutputStream()
    private val voice = Voice()
    private val pause = Voice()
    private val transcript = Transcript()
    private var socket: WebSocket? = null
    private var ready = false
    private var ended = false
    private var sentEnd = false
    private var failed = false
    private var commits = 0
    private var endedAt = 0L
    private var settleAt = 0L
    private var speech = byteArrayOf()
    private var lastCommit = ""
    private var timestamps: JSONObject? = null
    private var shown = ""
    private var confirmed = ""
    private val started = System.nanoTime()

    private fun now() = System.nanoTime() / 1_000_000

    @Synchronized fun start(key: String) {
        require(provider.matches(key) && model.id in provider.liveModels())
        val request = Request.Builder()
        if (openAI) request.url("wss://api.openai.com/v1/realtime?intent=transcription")
            .header("Authorization", "Bearer $key")
        else request.url(url(model.id, words, model.noVerbatim)).header("xi-api-key", key)
        connect(request.build())
    }

    @Synchronized internal fun connect(request: Request) {
        if (!failed) socket = client.newWebSocket(request, this)
    }

    @Synchronized override fun onOpen(webSocket: WebSocket, response: Response) {
        if (!openAI) return
        val transcription = JSONObject().put("model", model.id).put("languages", JSONArray().put("ko"))
        val keywords = words.terms.filter { '<' !in it && '>' !in it }
        if (keywords.isNotEmpty()) transcription.put("keywords", JSONArray(keywords))
        val input = JSONObject().put("format", JSONObject().put("type", "audio/pcm").put("rate", 24000))
            .put("turn_detection", JSONObject.NULL).put("transcription", transcription)
        send(JSONObject().put("type", "session.update").put("session",
            JSONObject().put("type", "transcription").put("audio", JSONObject().put("input", input))))
    }

    private fun send(message: JSONObject) {
        val ws = socket ?: return
        if (ws.queueSize() > 2_000_000 || !ws.send(message.toString())) fail()
    }

    private fun commit() {
        send(JSONObject().put("type", "input_audio_buffer.commit"))
        commits++
    }

    /** AudioRecord supplies 16 kHz mono PCM16. */
    @Synchronized fun push(pcm: ShortArray, count: Int) {
        if (ended || failed) return
        val bytes = ByteArray(count * 2)
        for (i in 0 until count) {
            bytes[i * 2] = pcm[i].toInt().toByte()
            bytes[i * 2 + 1] = (pcm[i].toInt() shr 8).toByte()
        }
        // 30 s of backlog means the connection cannot keep up.
        if (pending.size() + bytes.size > 30 * RATE * 2) return fail()
        pending.write(bytes)
        heard.write(bytes)
        if (heard.size() >= PACKET) {
            val block = heard.toByteArray()
            var at = 0
            while (block.size - at >= PACKET) {
                voice.feed(block, at, PACKET)
                at += PACKET
            }
            heard.reset()
            heard.write(block, at, block.size - at)
            show()
        }
        flush()
    }

    // OpenAI accepts 24 kHz only: two input samples become three.
    private fun upsample(bytes: ByteArray, offset: Int, length: Int): ByteArray {
        val out = ByteArrayOutputStream(length * 3 / 2)
        fun sample(value: Int) {
            out.write(value)
            out.write(value shr 8)
        }
        fun read(i: Int) = ((bytes[i].toInt() and 255) or (bytes[i + 1].toInt() shl 8))
        var i = offset
        while (i + 4 <= offset + length) {
            val a = read(i)
            val b = read(i + 2)
            sample(a); sample((a + b) / 2); sample(b)
            i += 4
        }
        if (i + 2 <= offset + length) sample(read(i))
        return out.toByteArray()
    }

    private fun flush() {
        if (!ready || sentEnd || failed) return
        if (!ended && pending.size() <= PACKET) return
        val bytes = pending.toByteArray()
        pending.reset()
        var offset = 0
        // Hold the last block back so the final message is never empty.
        while (offset < bytes.size && (ended || bytes.size - offset > PACKET)) {
            val length = minOf(PACKET, bytes.size - offset)
            val last = ended && offset + length == bytes.size
            if (openAI) {
                send(JSONObject().put("type", "input_audio_buffer.append")
                    .put("audio", upsample(bytes, offset, length).toByteString().base64()))
                pause.feed(bytes, offset, length)
                if (pause.paused) {
                    commit()
                    pause.committed()
                }
            } else send(JSONObject().put("message_type", "input_audio_chunk")
                .put("audio_base_64", bytes.toByteString(offset, length).base64())
                .put("sample_rate", RATE).put("commit", last))
            offset += length
        }
        pending.write(bytes, offset, bytes.size - offset)
        if (ended) {
            sentEnd = true
            endedAt = now()
            // Committing less than 100 ms, or only silence, is rejected or wasted.
            if (openAI && (commits == 0 || pause.fresh) && pause.bytes >= PACKET) commit()
        }
    }

    // Trailing dots mean speech is being heard that has no text yet.
    private fun show() {
        // Defer a late commit until its timestamp check or final delivery.
        if (!openAI && sentEnd) return
        var text = transcript.display()
        if (!transcript.pending && voice.listening) text = joined(text, "...")
        if (text != shown || confirmed != transcript.stable) {
            shown = text
            confirmed = transcript.stable
            partial(text, confirmed)
        }
    }

    @Synchronized fun finish(speech: ByteArray = byteArrayOf()) {
        this.speech = speech
        ended = true
        flush()
    }

    @Synchronized private fun poll(): Pair<Boolean, String?> {
        if (failed) return true to null
        // The connection never became ready.
        if (!ready && (System.nanoTime() - started) / 1_000_000 > 12_000) {
            fail()
            return true to null
        }
        val complete = sentEnd && if (openAI) transcript.settled >= commits
            else (settleAt != 0L && now() - settleAt >= SETTLE_MS) ||
                // Nothing was left to commit after the server's own VAD.
                (now() - endedAt >= 6000 && transcript.interim.isEmpty())
        return complete to if (complete) checkedText(transcript.stable, timestamps, speech) else null
    }

    /** Waits for the whole transcript after finish(); null means send the recording instead. */
    fun await(cancelled: () -> Boolean, timeoutMs: Long = 25_000): String? {
        val deadline = now() + timeoutMs
        while (!cancelled() && now() < deadline) {
            val (complete, text) = poll()
            if (complete) {
                close()
                return text
            }
            Thread.sleep(20)
        }
        cancel()
        return null
    }

    @Synchronized override fun onMessage(webSocket: WebSocket, text: String) {
        if (failed) return
        try {
            val event = JSONObject(text)
            val kind = event.getString(if (openAI) "type" else "message_type")
            val id = event.optString("item_id")
            when (kind) {
                "session.updated", "transcription_session.updated", "session_started" -> {
                    ready = true
                    flush()
                    return
                }
                "input_audio_buffer.committed" -> {
                    transcript.turn(id)
                    return
                }
                "conversation.item.input_audio_transcription.delta" ->
                    transcript.delta(id, event.getString("delta"))
                "conversation.item.input_audio_transcription.completed" ->
                    transcript.done(id, event.getString("transcript"))
                "partial_transcript" -> {
                    // Require fresh voice activity to start a new partial.
                    if (transcript.interim.isNotEmpty() || voice.fresh)
                        transcript.hear(event.getString("text"))
                    if (transcript.interim.isNotEmpty()) settleAt = 0
                }
                "committed_transcript" -> {
                    val text = event.getString("text")
                    if (text.isNotBlank()) {
                        timestamps = null
                        lastCommit = text
                    }
                    transcript.commit(text)
                    voice.committed()
                    if (sentEnd) settleAt = now()
                }
                "committed_transcript_with_timestamps" -> {
                    if (event.optString("text") == lastCommit) timestamps = event
                    return
                }
                else -> {
                    // Too little audio for the last commit: the committed text is complete.
                    if (sentEnd && (kind == "commit_throttled" || kind == "insufficient_audio_activity"))
                        settleAt = now()
                    else if ("error" in kind || kind.endsWith(".failed") ||
                        (event.has("error") && !event.isNull("error"))) fail()
                    return
                }
            }
            show()
        } catch (_: Exception) { fail() }
    }

    private fun fail() {
        failed = true
        socket?.cancel()
        socket = null
        pending.reset()
    }

    @Synchronized private fun close() {
        socket?.close(1000, null)
        socket = null
    }

    @Synchronized fun cancel() = fail()

    @Synchronized override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
        if (socket === webSocket) fail()
    }

    @Synchronized override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
        if (socket === webSocket && !(sentEnd && settleAt != 0L)) fail()
    }
}
