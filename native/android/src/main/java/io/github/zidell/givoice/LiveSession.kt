package io.github.zidell.givoice

import okhttp3.*
import okio.ByteString.Companion.toByteString
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.util.concurrent.CompletableFuture
import java.util.concurrent.TimeUnit

internal fun Provider.liveModels(): List<String> = when (this) {
    Provider.OpenAI -> listOf("gpt-live-transcribe")
    Provider.ElevenLabs -> listOf("scribe_v3_live", "scribe_v2_realtime")
    Provider.Groq -> emptyList()
}

// Only replace text still owned by this session. Terminals expose no editable
// buffer: commit complete words there, without synthesizing destructive keys.
internal class LiveDraft {
    var written = ""
        private set
    var edited = false
        private set
    var review = false
    private val punctuation = charArrayOf('.', ',', '!', '?', '。', '！', '？')
    private fun continuation(target: String): String? {
        val word = written.substringAfterLast(' ').trimEnd(*punctuation)
        if (word.isEmpty() || '[' in target) return null
        val tokens = target.split(' ')
        val end = tokens.indices.singleOrNull { tokens[it].trimEnd(*punctuation) == word } ?: return null
        return target.drop(tokens.take(end + 1).joinToString(" ").length)
    }
    private var frozen = ""
    fun userEdit() {
        edited = true
        frozen = written
    }

    fun update(next: String, final: Boolean, readable: Boolean,
               write: (remove: Int, append: String, first: Boolean) -> Boolean): Boolean {
        val target = if (readable || final) next else next.substringBeforeLast(' ', "")
        if (target == written) return true
        if (!target.startsWith(frozen)) return !final
        val prefix = written.commonPrefixWith(target).length
        if (prefix < written.length && (!readable || edited)) {
            review = true
            val tail = continuation(target)
            if (tail.isNullOrEmpty()) {
                if (!final && !edited && target.length >= written.length) written = target
                return !final
            }
            if (!write(0, tail, false)) return false
            written = target
            return true
        }
        val insert = target.substring(prefix)
        if (!write(written.length - prefix, insert, written.isEmpty() && !edited)) return false
        written = target
        return true
    }
}

internal class LiveSession(
    val provider: Provider, val model: ModelChoice, val words: Vocabulary,
    private val partial: (String) -> Unit
) : WebSocketListener() {
    companion object {
        private val client = OkHttpClient.Builder().followRedirects(false)
            .retryOnConnectionFailure(false).pingInterval(15, TimeUnit.SECONDS).build()
    }
    val draft = LiveDraft()
    val result = CompletableFuture<String>()
    private val openAI = provider == Provider.OpenAI
    private val pending = ByteArrayOutputStream()
    private var socket: WebSocket? = null
    private var ready = false
    private var ended = false
    private var committed = false
    private var segmentBytes = 0
    private var checkpoints = 0
    private var stable = ""
    private val delta = StringBuilder()

    @Synchronized fun start(key: String) {
        require(provider.matches(key) && model.id in provider.liveModels())
        val request = Request.Builder()
        if (openAI) {
            request.url("wss://api.openai.com/v1/realtime?intent=transcription")
                .header("Authorization", "Bearer $key")
        } else {
            request.url("wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id="+model.id+
                "&audio_format=pcm_16000&commit_strategy=manual&language_code=ko")
                .header("xi-api-key", key)
        }
        connect(request.build())
    }

    @Synchronized internal fun connect(request: Request) {
        if (!result.isDone) socket = client.newWebSocket(request, this)
    }

    @Synchronized override fun onOpen(webSocket: WebSocket, response: Response) {
        if (openAI) send(JSONObject("""{"type":"session.update","session":{"type":"transcription",
            "audio":{"input":{"format":{"type":"audio/pcm","rate":24000},
            "transcription":{"model":"gpt-live-transcribe"},"turn_detection":null}}}}"""))
    }

    private fun send(message: JSONObject) {
        val ws = socket ?: return
        if (ws.queueSize() > 1_000_000 || !ws.send(message.toString())) cancel()
    }

    // AudioRecord supplies 16 kHz mono PCM16. Convert pairs to three samples
    // for OpenAI, preserving the last sample across odd-sized reads.
    private var previous: Int? = null
    private fun sample(value: Int) {
        pending.write(value)
        pending.write(value shr 8)
    }
    @Synchronized fun push(pcm: ShortArray, count: Int) {
        if (ended || result.isDone) return
        for (i in 0 until count) {
            val x = pcm[i].toInt()
            if (!openAI) sample(x) else {
                val a = previous
                if (a == null) previous = x else {
                    sample(a); sample((a + x) / 2); sample(x)
                    previous = null
                }
            }
        }
        if (pending.size() > 720_000) cancel() else flush()
    }

    private fun flush() {
        if (!ready || committed || result.isDone) return
        val block = if (openAI) 4800 else 3200
        if (!ended && pending.size() <= block) return
        val bytes = pending.toByteArray()
        pending.reset()
        var offset = 0
        while (offset < bytes.size && (ended || bytes.size - offset > block)) {
            val length = minOf(block, bytes.size - offset)
            val audio = bytes.toByteString(offset, length).base64()
            offset += length
            if (openAI) send(JSONObject().put("type", "input_audio_buffer.append").put("audio", audio))
            else {
                segmentBytes += length
                val checkpoint = !ended && segmentBytes >= 20 * 32000 &&
                    (segmentBytes >= 24 * 32000 || (offset - length until offset step 2).all { i ->
                        val sample = (bytes[i].toInt() and 255) or (bytes[i + 1].toInt() shl 8)
                        sample in -512..512
                    })
                if (checkpoint) {
                    checkpoints++
                    segmentBytes = 0
                }
                send(JSONObject().put("message_type", "input_audio_chunk").put("audio_base_64", audio)
                    .put("sample_rate", 16000).put("commit", checkpoint || (ended && offset == bytes.size)))
            }
        }
        if (ended) {
            committed = true
            if (openAI) send(JSONObject().put("type", "input_audio_buffer.commit"))
        } else pending.write(bytes, offset, bytes.size - offset)
    }

    @Synchronized fun finish() {
        previous?.let { sample(it) }
        ended = true
        flush()
    }

    @Synchronized override fun onMessage(webSocket: WebSocket, text: String) {
        if (result.isDone) return
        try {
            val event = JSONObject(text)
            val kind = event.optString(if (openAI) "type" else "message_type")
            when (kind) {
                "session.updated", "transcription_session.updated", "session_started" -> {
                    ready = true
                    flush()
                }
                "conversation.item.input_audio_transcription.delta" -> {
                    delta.append(event.getString("delta"))
                    partial(delta.toString())
                }
                "partial_transcript" -> event.getString("text").trimStart().takeIf { it.isNotEmpty() }
                    ?.let { partial(stable + it) }
                "conversation.item.input_audio_transcription.completed", "committed_transcript" -> {
                    val value = stable + event.getString(if (openAI) "transcript" else "text").trim()
                    if (committed && checkpoints == 0) {
                        result.complete(value.trimEnd())
                        webSocket.close(1000, null)
                    } else {
                        if (checkpoints > 0) checkpoints-- else segmentBytes = 0
                        stable = if (value.isBlank()) "" else value.trimEnd() + " "
                        delta.setLength(0)
                        delta.append(stable)
                        partial(stable)
                    }
                }
                else -> if (event.has("error") || kind.contains("error") || kind.endsWith(".failed")) cancel()
            }
        } catch (_: Exception) { cancel() }
    }

    @Synchronized fun cancel() {
        result.completeExceptionally(IOException("Live transcription interrupted"))
        socket?.cancel()
        socket = null
        pending.reset()
    }
    override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) = cancel()
    override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
        if (!result.isDone) cancel()
    }
}
