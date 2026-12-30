package io.github.zidell.givoice

import org.json.JSONObject
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.Request
import okhttp3.RequestBody
import okio.BufferedSink
import java.io.IOException
import java.io.OutputStream
import java.util.UUID

internal data class WordRule(val from: String, val to: String, val command: Boolean) {
    fun encode() = from.trim() + (if (command) " ==> " else " => ") + to.trim()

    companion object {
        fun parse(line: String): WordRule {
            val parts = line.split(if ("=>" in line) "=>" else "->", limit = 2)
            require(parts.size == 2)
            val command = "=>" in line && parts.first().endsWith('=')
            val from = (if (command) parts.first().dropLast(1) else parts.first()).trim()
            require(from.isNotEmpty())
            return WordRule(from, parts.last().trim(), command)
        }
    }
}

// Match desktop cleanup before applying user rules. Preserve an unmatched opening bracket.
private fun cleanTranscript(raw: String): String = buildString(raw.length) {
    var index = 0
    var pendingSpace = false
    var scanTags = true
    while (index < raw.length) {
        val ch = raw[index++]
        if (scanTags && ch == '[') {
            val close = raw.indexOf(']', index)
            if (close >= 0) {
                index = close + 1
                continue
            }
            scanTags = false
        }
        if (ch.isWhitespace()) {
            pendingSpace = isNotEmpty()
        } else {
            if (pendingSpace) append(' ')
            pendingSpace = false
            append(ch)
        }
    }
}

// Same bound and Hangul decomposition as givoice_commands.h. Keep JVM
// command matching independent of microphone and native library loading.
private fun commandUnits(text: String): IntArray {
    if (text.length > 256 || text.codePointCount(0, text.length) > 128) return intArrayOf()
    return buildList<Int> {
        text.codePoints().forEachOrdered { cp ->
            if (cp in 0xac00..0xd7a3) {
                val c = cp - 0xac00
                add(0x1100 + c / 588)
                add(0x1161 + c / 28 % 21)
                if (c % 28 != 0) add(0x11a7 + c % 28)
            } else add(cp)
        }
    }.toIntArray()
}

private fun commandScore(a: IntArray, b: IntArray): Int {
    if (a.isEmpty() || b.isEmpty()) return 0
    val row = IntArray(b.size + 1) { it }
    for (i in a.indices) {
        var diagonal = row[0]
        row[0] = i + 1
        for (j in b.indices) {
            val edit = diagonal + if (a[i] == b[j]) 0 else 1
            diagonal = row[j + 1]
            row[j + 1] = minOf(edit, diagonal + 1, row[j] + 1)
        }
    }
    val longest = maxOf(a.size, b.size)
    return (longest - row.last()) * 10000 / longest
}

internal class Vocabulary(names: String, rules: String, private val similarity: Int = 100) {
    val terms = names.lines().map { it.trim() }.filter { it.isNotEmpty() }.distinct()
    val prompt = "고유명사 표기 참고: " + terms.joinToString(", ")
    private fun commandKey(value: String) =
        value.filterNot { it in ".,!?;:…。，、！？；：‘’“”'\"「」『』（）()" }.trim().lowercase()

    private val commands = mutableMapOf<String, String>()
    private val replacements = rules.lines().filter { it.isNotBlank() }.map(WordRule::parse).filter { rule ->
        if (rule.command) {
            val aliases = rule.from.split(',').map(::commandKey).filter { it.isNotEmpty() }
            require(aliases.isNotEmpty() && rule.to.length <= 100_000)
            aliases.forEach { if (it !in commands) commands[it] = rule.to }
        }
        !rule.command
    }

    fun applyTo(raw: String, provider: Provider, final: Boolean = true): String {
        val text = cleanTranscript(raw)
        if (provider != Provider.ElevenLabs && terms.isNotEmpty()) {
            val candidate = text.trimEnd('.', '。', '!', ' ')
            if (candidate == prompt || candidate == "이 녹음에는 다음 용어가 포함됩니다: " + terms.joinToString(", ")) return ""
        }
        if (final && commands.isNotEmpty()) {
            val spoken = commandKey(text)
            commands[spoken]?.let { return it }
            if (similarity in 1..99) {
                val left = commandUnits(spoken)
                var score = similarity * 100 - 1
                var best: String? = null
                if (left.isNotEmpty()) for ((alias, output) in commands) {
                    val match = commandScore(left, commandUnits(alias))
                    if (match > score) {
                        best = output
                        score = match
                    }
                }
                best?.let { return it }
            }
        }
        return replacements.fold(text) { result, (from, to) ->
            buildString {
                var start = 0
                while (true) {
                    val next = result.indexOf(from, start)
                    if (next < 0) break
                    require(length.toLong() + next - start + to.length <= 100_000)
                    append(result, start, next)
                    append(to)
                    start = next + from.length
                }
                append(result, start, result.length)
            }
        }
    }
}

internal class ServiceFailure(val status: Int) : IOException()

internal fun retryable(error: Throwable): Boolean = when (error) {
    is ServiceFailure -> error.status in listOf(408, 429) || error.status in 500..599
    is IOException -> true
    else -> false
}

enum class Provider(val endpoint: String, val preferred: String, private val prefix: String) {
    Groq("https://api.groq.com/openai/v1/audio/transcriptions", "whisper-large-v3-turbo", "gsk_"),
    OpenAI("https://api.openai.com/v1/audio/transcriptions", "gpt-transcribe", "sk-"),
    ElevenLabs("https://api.elevenlabs.io/v1/speech-to-text", "scribe_v3", "sk_");

    fun matches(token: String) = token.startsWith(prefix) && token.length >= 8 && token.none { it.isWhitespace() }
    val keyMask get() = prefix + "••••••••"

    internal fun writeBody(out: OutputStream, boundary: String, audio: ByteArray, words: Vocabulary, model: ModelChoice) {
        fun line(value: String) = out.write((value + "\r\n").toByteArray())
        fun field(name: String, value: String) {
            line("--$boundary")
            line("Content-Disposition: form-data; name=\"$name\"")
            line("")
            line(value)
        }
        field(if (this == ElevenLabs) "model_id" else "model", model.id)
        // Leave audio event tagging at the desktop default. Strip tags locally.
        if (this == ElevenLabs && model.supportsNoVerbatim) field("no_verbatim", model.noVerbatim.toString())
        field(if (this == ElevenLabs) "language_code" else "language", "ko")
        if (this == ElevenLabs) words.terms.forEach { field("keyterms", it) }
        else if (words.terms.isNotEmpty()) field("prompt", words.prompt)
        line("--$boundary")
        line("Content-Disposition: form-data; name=\"file\"; filename=\"voice.webm\"")
        line("Content-Type: audio/webm")
        line("")
        out.write(audio)
        line("")
        line("--$boundary--")
    }

    internal fun transcribe(audio: ByteArray, token: String, words: Vocabulary, model: ModelChoice,
                            exchange: Exchange): String {
        require(matches(token))
        return send(endpoint, audio, token, words, model, exchange)
    }

    internal fun send(url: String, audio: ByteArray, token: String, words: Vocabulary, model: ModelChoice,
                      exchange: Exchange = Exchange()): String {
        val boundary = "Givoice-" + UUID.randomUUID()
        val body = object : RequestBody() {
            override fun contentType() = "multipart/form-data; boundary=$boundary".toMediaType()
            override fun isOneShot() = true
            override fun writeTo(sink: BufferedSink) {
                writeBody(sink.outputStream(), boundary, audio, words, model)
            }
        }
        val request = Request.Builder().url(url).post(body)
        if (this == ElevenLabs) request.header("xi-api-key", token)
        else request.header("Authorization", "Bearer $token")
        return (JSONObject(exchange.read(request.build())).get("text") as String).trim()
    }
}
