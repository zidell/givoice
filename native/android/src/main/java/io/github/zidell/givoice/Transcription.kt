package io.github.zidell.givoice

import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.net.URI
import java.net.HttpURLConnection
import java.util.UUID
import javax.net.ssl.HttpsURLConnection

internal class Vocabulary(names: String, rules: String) {
    val terms = names.lines().map { it.trim() }.filter { it.isNotEmpty() }.distinct()
    val prompt = "고유명사 표기 참고: " + terms.joinToString(", ")
    private val replacements = rules.lines().filter { it.isNotBlank() }.map { line ->
        val pieces = line.split(if ("=>" in line) "=>" else "->", limit = 2)
        require(pieces.size == 2 && pieces.first().isNotBlank())
        pieces.first().trim() to pieces.last().trim()
    }

    fun applyTo(text: String): String {
        if (terms.isNotEmpty() && text.trim().trimEnd('.', '。', '!', ' ') == prompt) return ""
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

    internal fun writeBody(out: OutputStream, boundary: String, audio: File, words: Vocabulary, model: ModelChoice) {
        fun line(value: String) = out.write((value + "\r\n").toByteArray())
        fun field(name: String, value: String) {
            line("--$boundary")
            line("Content-Disposition: form-data; name=\"$name\"")
            line("")
            line(value)
        }
        field(if (this == ElevenLabs) "model_id" else "model", model.id)
        if (this == ElevenLabs && model.supportsNoVerbatim) field("no_verbatim", model.noVerbatim.toString())
        field(if (this == ElevenLabs) "language_code" else "language", "ko")
        if (this == ElevenLabs) words.terms.forEach { field("keyterms", it) }
        else if (words.terms.isNotEmpty()) field("prompt", words.prompt)
        line("--$boundary")
        line("Content-Disposition: form-data; name=\"file\"; filename=\"voice.webm\"")
        line("Content-Type: audio/webm")
        line("")
        audio.inputStream().use { it.copyTo(out) }
        line("")
        line("--$boundary--")
    }

    internal fun transcribe(audio: File, token: String, words: Vocabulary, model: ModelChoice): String {
        require(matches(token))
        val connection = URI.create(endpoint).toURL().openConnection() as HttpsURLConnection
        return send(connection, audio, token, words, model)
    }

    internal fun send(connection: HttpURLConnection, audio: File, token: String, words: Vocabulary, model: ModelChoice): String {
        val boundary = "Givoice-" + UUID.randomUUID()
        try {
            with(connection) {
                connectTimeout = 10000
                readTimeout = 60000
                instanceFollowRedirects = false
                doOutput = true
                requestMethod = "POST"
                setRequestProperty("Content-Type", "multipart/form-data; boundary=$boundary")
                if (this@Provider == ElevenLabs) setRequestProperty("xi-api-key", token)
                else setRequestProperty("Authorization", "Bearer $token")
                outputStream.use { writeBody(it, boundary, audio, words, model) }
                val status = responseCode
                if (status !in 200..299) throw ServiceFailure(status)
                val body = inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                return (JSONObject(body).get("text") as String).trim()
            }
        } finally {
            connection.disconnect()
        }
    }
}
