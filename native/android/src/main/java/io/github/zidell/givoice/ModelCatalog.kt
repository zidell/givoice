package io.github.zidell.givoice

import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URI
import javax.net.ssl.HttpsURLConnection

internal data class ModelChoice(val id: String, val noVerbatim: Boolean = true) {
    val supportsNoVerbatim get() = id in setOf("scribe_v3", "scribe_v2", "scribe_v2_medical")
}

internal object ModelCatalog {
    private val dated = Regex("-[0-9]{4}-[0-9]{2}-[0-9]{2}$")
    private val scribe = Regex("scribe_[a-z0-9_]+")

    fun fetch(provider: Provider, token: String): List<String> {
        val endpoint = when (provider) {
            Provider.OpenAI -> "https://api.openai.com/v1/models"
            Provider.Groq -> "https://api.groq.com/openai/v1/models"
            Provider.ElevenLabs -> "https://api.elevenlabs.io/openapi.json"
        }
        return read(URI.create(endpoint).toURL().openConnection() as HttpsURLConnection, provider, token)
    }

    fun read(connection: HttpURLConnection, provider: Provider, token: String): List<String> {
        try {
            connection.connectTimeout = 10000
            connection.readTimeout = 10000
            connection.instanceFollowRedirects = false
            if (provider != Provider.ElevenLabs) {
                require(provider.matches(token))
                connection.setRequestProperty("Authorization", "Bearer $token")
            }
            val status = connection.responseCode
            if (status !in 200..299) throw ServiceFailure(status)
            return parse(provider, JSONObject(connection.inputStream.bufferedReader().use { it.readText() }))
        } finally {
            connection.disconnect()
        }
    }

    fun parse(provider: Provider, root: JSONObject): List<String> {
        val ids = sortedSetOf<String>()
        if (provider == Provider.ElevenLabs) {
            // Follow the upload request schema, not the speech synthesis model list.
            val schema = root.getJSONObject("paths").getJSONObject("/v1/speech-to-text")
                .getJSONObject("post").getJSONObject("requestBody").getJSONObject("content")
                .getJSONObject("multipart/form-data").getJSONObject("schema")
            val ref = schema.optString("\$ref")
            val upload = if (ref.startsWith("#/components/schemas/")) {
                root.getJSONObject("components").getJSONObject("schemas").getJSONObject(ref.substringAfterLast('/'))
            } else schema
            val model = upload.getJSONObject("properties").getJSONObject("model_id")
            for (name in listOf("enum", "examples")) {
                val values = model.optJSONArray(name) ?: continue
                for (i in 0 until values.length()) {
                    val id = values.optString(i)
                    if (scribe.matches(id) && !id.endsWith("_live") && "realtime" !in id) ids.add(id)
                }
            }
        } else {
            val models = root.getJSONArray("data")
            for (i in 0 until models.length()) {
                val item = models.optJSONObject(i) ?: continue
                val id = item.optString("id")
                val supported = if (provider == Provider.OpenAI) "transcribe" in id || id == "whisper-1"
                    else id.startsWith("whisper-")
                if (supported && !dated.containsMatchIn(id) && item.optBoolean("active", true)) ids.add(id)
            }
        }
        check(ids.isNotEmpty())
        return ids.toList()
    }
}
