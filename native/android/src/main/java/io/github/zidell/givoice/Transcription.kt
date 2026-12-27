package io.github.zidell.givoice

import org.json.JSONObject
import java.io.File
import java.io.OutputStream
import java.net.URI
import java.util.UUID
import javax.net.ssl.HttpsURLConnection

enum class Provider(val endpoint: String, val model: String) {
    Groq("https://api.groq.com/openai/v1/audio/transcriptions", "whisper-large-v3-turbo"),
    OpenAI("https://api.openai.com/v1/audio/transcriptions", "gpt-4o-mini-transcribe"),
    ElevenLabs("https://api.elevenlabs.io/v1/speech-to-text", "scribe_v2");

    fun writeBody(out: OutputStream, boundary: String, audio: File) {
        fun line(value: String) = out.write((value + "\r\n").toByteArray())
        fun field(name: String, value: String) {
            line("--$boundary")
            line("Content-Disposition: form-data; name=\"$name\"")
            line("")
            line(value)
        }
        field(if (this == ElevenLabs) "model_id" else "model", model)
        field(if (this == ElevenLabs) "language_code" else "language", "ko")
        line("--$boundary")
        line("Content-Disposition: form-data; name=\"file\"; filename=\"voice.m4a\"")
        line("Content-Type: audio/mp4")
        line("")
        audio.inputStream().use { it.copyTo(out) }
        line("")
        line("--$boundary--")
    }

    fun transcribe(audio: File, token: String): String {
        val boundary = "Givoice-" + UUID.randomUUID()
        val connection = URI.create(endpoint).toURL().openConnection() as HttpsURLConnection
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
                outputStream.use { writeBody(it, boundary, audio) }
                check(responseCode in 200..299)
                return JSONObject(inputStream.bufferedReader().use { it.readText() }).getString("text").trim()
            }
        } finally {
            connection.disconnect()
        }
    }
}
