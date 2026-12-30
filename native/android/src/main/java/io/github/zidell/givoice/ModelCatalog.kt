package io.github.zidell.givoice

import org.json.JSONObject
import okhttp3.Request

internal data class ModelChoice(val id: String, val noVerbatim: Boolean = true) {
    val supportsNoVerbatim get() = id in setOf("scribe_v3", "scribe_v2", "scribe_v2_medical", "scribe_v3_live", "scribe_v2_realtime")
}

internal object ModelCatalog {
    private val dated = Regex("-[0-9]{4}-[0-9]{2}-[0-9]{2}$")
    private val scribe = Regex("scribe_[a-z0-9_]+")

    fun fetch(provider: Provider, token: String, exchange: Exchange): List<String> {
        val endpoint = when (provider) {
            Provider.OpenAI -> "https://api.openai.com/v1/models"
            Provider.Groq -> "https://api.groq.com/openai/v1/models"
            Provider.ElevenLabs -> "https://api.elevenlabs.io/openapi.json"
        }
        return read(endpoint, provider, token, exchange)
    }

    fun read(endpoint: String, provider: Provider, token: String, exchange: Exchange = Exchange()): List<String> {
        val request = Request.Builder().url(endpoint)
        if (provider != Provider.ElevenLabs) {
            require(provider.matches(token))
            request.header("Authorization", "Bearer $token")
        }
        return parse(provider, JSONObject(exchange.read(request.build(), 20)))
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
