package io.github.zidell.givoice

import android.text.InputType.*
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.HttpURLConnection
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.MockResponse
import org.json.JSONObject

class VoiceTest {
    @Test fun chatButtonsRequireAnExactSendAction() {
        for (label in listOf("보내기", "전송", "메시지 보내기", "Send message", "SEND"))
            assertTrue(ChatSend.matches(label))
        for (label in listOf("송금하기", "사진 전송", "전송 취소", "Send money", "Voice message"))
            assertFalse(ChatSend.matches(label))
        assertFalse(ChatSend.matches(null))
    }
    @Test fun savedKeyMasksOnlyUsePublicPrefixes() {
        assertEquals("sk-••••••••", Provider.OpenAI.keyMask)
        assertEquals("sk_••••••••", Provider.ElevenLabs.keyMask)
        assertEquals("gsk_••••••••", Provider.Groq.keyMask)
    }
    @Test fun discoverLiveCatalogWithoutAddingStaticModels() {
        val catalog = JSONObject("""{"data":[{"id":"whisper-1"},{"id":"gpt-transcribe"},
            {"id":"gpt-transcribe-2026-01-01"},{"id":"gpt-transcribe"},{"id":"tts"},
            {"id":"whisper-new"},{"id":"whisper-disabled","active":false}]}""")
        assertEquals(listOf("gpt-transcribe", "whisper-1"), ModelCatalog.parse(Provider.OpenAI, catalog))
        assertEquals(listOf("whisper-1", "whisper-new"), ModelCatalog.parse(Provider.Groq, catalog))
        val spec = JSONObject("""{"paths":{"/v1/speech-to-text":{"post":{"requestBody":{"content":{
            "multipart/form-data":{"schema":{"${'$'}ref":"#/components/schemas/Upload"}}}}}}},
            "components":{"schemas":{"Upload":{"properties":{"model_id":{
            "enum":["scribe_v3","scribe_v4_live","scribe_realtime","bad"],
            "examples":["scribe_v3","scribe_v5"]}}}}}}""")
        assertEquals(listOf("scribe_v3", "scribe_v5"), ModelCatalog.parse(Provider.ElevenLabs, spec))
        val server = MockWebServer()
        try {
            server.start(java.net.InetAddress.getLoopbackAddress(), 0)
            server.enqueue(MockResponse().setBody(spec.toString()))
            val url = server.url("/openapi.json").toUrl()
            ModelCatalog.read(url.openConnection() as HttpURLConnection, Provider.ElevenLabs, "")
            val request = server.takeRequest()
            assertNull(request.getHeader("Authorization"))
            assertNull(request.getHeader("xi-api-key"))
        } finally {
            server.shutdown()
        }
    }

    @Test fun selectedModelIsSentInsteadOfPreferredModel() {
        val file = File.createTempFile("voice", ".webm")
        try {
            for ((provider, id) in listOf(Provider.OpenAI to "whisper-1", Provider.ElevenLabs to "scribe_v2",
                Provider.Groq to "whisper-large-v3")) {
                val output = ByteArrayOutputStream()
                provider.writeBody(output, "test", file, Vocabulary("", ""), ModelChoice(id, false))
                val body = output.toString("UTF-8")
                assertTrue(body.contains("\r\n\r\n$id\r\n"))
                assertFalse(body.contains(provider.preferred))
                if (provider == Provider.ElevenLabs) assertTrue(body.contains("no_verbatim\"\r\n\r\nfalse"))
            }
        } finally {
            file.delete()
        }
    }
    @Test fun sendToLoopbackAndHandleProviderResponses() {
        val server = MockWebServer()
        val audio = File.createTempFile("voice", ".webm")
        val words = Vocabulary("Givoice", "지보이스 => Givoice")
        try {
            audio.writeBytes(byteArrayOf(1, 2, 3, 4))
            server.start(java.net.InetAddress.getLoopbackAddress(), 0)
            for (provider in Provider.entries) {
                fun send(status: Int): String {
                    server.enqueue(MockResponse().setResponseCode(status).setBody("""{"text":"  지보이스 테스트  "}"""))
                    val url = server.url("/$provider").toUrl()
                    return provider.send(url.openConnection() as HttpURLConnection, audio, "", words, ModelChoice(provider.preferred))
                }
                assertEquals("Givoice 테스트", words.applyTo(send(200)))
                val request = server.takeRequest()
                val auth = if (provider == Provider.ElevenLabs) "xi-api-key" else "Authorization"
                assertEquals("POST", request.method)
                assertNotNull(request.getHeader(auth))
                assertTrue(request.getHeader("Content-Type")!!.startsWith("multipart/form-data; boundary="))
                val body = request.body.readUtf8()
                assertTrue(body.contains("Givoice") && body.contains("voice.webm"))
                assertTrue(body.contains("Content-Type: audio/webm"))
                for (status in listOf(401, 429, 503)) {
                    val failure = assertThrows(ServiceFailure::class.java) { send(status) }
                    assertEquals(status, failure.status)
                    server.takeRequest()
                }
            }
        } finally {
            server.shutdown()
            audio.delete()
        }
    }
    @Test fun rejectSecretFieldsEvenWithFlags() {
        for (variant in listOf(TYPE_TEXT_VARIATION_PASSWORD, TYPE_TEXT_VARIATION_VISIBLE_PASSWORD,
            TYPE_TEXT_VARIATION_WEB_PASSWORD)) {
            assertTrue(password(TYPE_CLASS_TEXT or variant or TYPE_TEXT_FLAG_NO_SUGGESTIONS))
        }
        assertTrue(password(TYPE_CLASS_NUMBER or TYPE_NUMBER_VARIATION_PASSWORD))
        assertFalse(password(TYPE_CLASS_TEXT or TYPE_TEXT_VARIATION_EMAIL_ADDRESS))
        assertFalse(password(TYPE_CLASS_NUMBER or TYPE_NUMBER_FLAG_DECIMAL))
    }

    @Test fun providerSpecificFormAndBinaryAudio() {
        val audio = File.createTempFile("sample", ".webm")
        try {
            val bytes = byteArrayOf(0, 13, 10, -1, 0)
            audio.writeBytes(bytes)
            for (provider in Provider.entries) {
                val output = ByteArrayOutputStream()
                provider.writeBody(output, "test", audio, Vocabulary("Givoice\nCodex", ""), ModelChoice(provider.preferred))
                val body = output.toString("ISO-8859-1")
                val model = if (provider == Provider.ElevenLabs) "model_id" else "model"
                val language = if (provider == Provider.ElevenLabs) "language_code" else "language"
                val expected = when (provider) {
                    Provider.ElevenLabs -> "scribe_v3"
                    Provider.OpenAI -> "gpt-transcribe"
                    Provider.Groq -> "whisper-large-v3-turbo"
                }
                assertTrue(body.contains("name=\"$model\"\r\n\r\n" + expected + "\r\n"))
                assertEquals(provider == Provider.ElevenLabs, body.contains("name=\"no_verbatim\"\r\n\r\ntrue"))
                assertTrue(body.contains("name=\"$language\"\r\n\r\nko\r\n"))
                if (provider == Provider.ElevenLabs) {
                    assertEquals(2, body.split("name=\"keyterms\"").size - 1)
                    assertFalse(body.contains("name=\"prompt\""))
                } else {
                    assertTrue(output.toString("UTF-8").contains("고유명사 표기 참고: Givoice, Codex"))
                }
                assertTrue(body.endsWith("\r\n\r\n" + String(bytes, Charsets.ISO_8859_1) + "\r\n--test--\r\n"))
            }
        } finally {
            audio.delete()
        }
    }

    @Test fun vocabularyIsLiteralOrderedAndSkipsPromptEcho() {
        val words = Vocabulary(" Givoice \n\nGivoice\nCodex", "지보이스 => Givoice\nGivoice. -> 완료\n삭제 =>")
        assertEquals(listOf("Givoice", "Codex"), words.terms)
        assertEquals("완료 Givoice! ", words.applyTo("지보이스. 지보이스! 삭제"))
        assertEquals("", words.applyTo(words.prompt + "。"))
        assertTrue(runCatching { Vocabulary("", "=> 값") }.isFailure)
        assertTrue(runCatching { Vocabulary("", "형식 오류") }.isFailure)
    }

    @Test fun retryOnlyTransientFailures() {
        for (code in listOf(408, 429, 500, 503)) assertTrue(retryable(ServiceFailure(code)))
        for (code in listOf(400, 401, 403, 413)) assertFalse(retryable(ServiceFailure(code)))
        assertTrue(retryable(java.net.SocketTimeoutException()))
        assertFalse(retryable(IllegalStateException()))
    }
}
