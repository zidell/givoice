package io.github.zidell.givoice

import android.text.InputType.*
import android.view.inputmethod.EditorInfo.*
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.MockResponse
import org.json.JSONObject

class VoiceTest {
    @Test fun commandSimilarityOnlyOnFinalAndExactWins() {
        val rules = "취소 ==> cancel\n클리어, clear ==> /clear"
        val provider = Provider.OpenAI
        assertEquals("취쇼", Vocabulary("", rules).applyTo("취쇼", provider))
        assertEquals("취쇼", Vocabulary("", rules, 76).applyTo("취쇼", provider))
        val words = Vocabulary("", rules, 75)
        assertEquals("cancel", words.applyTo("취쇼!", provider))
        assertEquals("취쇼", words.applyTo("취쇼", provider, false))
        assertEquals("/clear", words.applyTo("ClEarR", provider))
        assertEquals("exact", Vocabulary("", "$rules\n취쇼 ==> exact", 75).applyTo("취쇼", provider))
        assertEquals("best", Vocabulary("", "abcde ==> first\nabcdf ==> best", 50).applyTo("abcdff", provider))
    }

    @Test fun returnPositionPreservesExistingChoicesAndDefaultsToCenter() {
        assertEquals(ReturnPosition.CENTER, ReturnPosition.read(null, null))
        assertEquals(ReturnPosition.CENTER, ReturnPosition.read("unknown", null))
        assertEquals(ReturnPosition.RIGHT, ReturnPosition.read(null, false))
        assertEquals(ReturnPosition.LEFT, ReturnPosition.read(null, true))
        for (position in ReturnPosition.entries) {
            assertEquals(position, ReturnPosition.read(position.name, null))
            assertEquals(position, ReturnPosition.read(position.name, false))
            assertEquals(position, ReturnPosition.read(position.name, true))
        }
    }

    @Test fun separateDictationOnlyWhenBothSidesHaveText() {
        assertEquals(" 다음", spacedText("앞", "다음"))
        assertEquals(" 다음", spacedText("앞", " 다음"))
        for (before in listOf(null, "", " ", "\n", "\t", "\u00a0"))
            assertEquals("다음", spacedText(before, "다음"))
    }

    @Test fun automaticSendDelayDependsOnlyOnTheEditorAction() {
        assertEquals(250L, autoSendDelayMs(standardSend = true))
        assertEquals(180L, autoSendDelayMs(standardSend = false))
    }

    @Test fun desktopCleanupPrecedesCommandsAndWordRules() {
        val words = Vocabulary("기보이스", "클리어, clear ==> /clear\n지보이스 => [Givoice]")
        for (provider in Provider.entries) {
            fun result(value: String) = words.applyTo(value, provider)
            assertEquals("크크크", result("크크크"))
            assertEquals("크크크", result(" [웃음] 크크크 [noise] "))
            assertEquals("", result("[쩝] [음악소리]"))
            assertEquals("", result(""))
            assertEquals("안녕 하세요", result("안녕\t[noise] \n  하세요"))
            assertEquals("안녕 [unfinished", result("안녕 [unfinished"))
            assertEquals("/clear", result("[쩝] CLEAR?"))
            assertEquals("[Givoice] 실행", result("지보이스 [noise] 실행"))
            assertEquals("기보이스", result("기보이스"))
            val echo = "이 녹음에는 다음 용어가 포함됩니다: 기보이스."
            assertEquals(if (provider == Provider.ElevenLabs) echo else "", result(echo))
        }
    }

    @Test fun commandAliasesMatchOnlyTheOriginalUtterance() {
        val rules = "클리어 => 일반\n지워 => 클리어\n/clear => other\n클리어, clear ==> /clear\nclear ==> /second\na,b => x,y"
        val vocab = Vocabulary("", rules)
        assertEquals(rules, rules.lines().joinToString("\n") { WordRule.parse(it).encode() })
        assertEquals("/clear", vocab.applyTo(" Clear?! ", Provider.Groq))
        assertEquals("/clear", vocab.applyTo("“클리어。”", Provider.Groq))
        assertEquals("일반 해줘", vocab.applyTo("클리어 해줘", Provider.Groq))
        assertEquals("클리어", vocab.applyTo("지워", Provider.Groq))
        assertEquals("!?", vocab.applyTo("!?", Provider.Groq))
        assertEquals("x,y", vocab.applyTo("a,b", Provider.Groq))
        assertEquals("a", vocab.applyTo("a", Provider.Groq))
        assertEquals("clear all", vocab.applyTo("clear all", Provider.Groq))
    }

    @Test fun rawAndUnspecifiedEditorsUseEnterInsteadOfAnUnspecifiedAction() {
        assertFalse(usesEditorAction(TYPE_NULL, IME_FLAG_NO_FULLSCREEN))
        assertFalse(usesEditorAction(TYPE_NULL, IME_ACTION_DONE))
        assertFalse(usesEditorAction(TYPE_CLASS_TEXT, IME_ACTION_UNSPECIFIED))
        assertFalse(usesEditorAction(TYPE_CLASS_TEXT, IME_ACTION_NONE))
        assertFalse(usesEditorAction(TYPE_CLASS_TEXT, IME_ACTION_NEXT or IME_FLAG_NO_ENTER_ACTION))
        assertTrue(usesEditorAction(TYPE_CLASS_TEXT, IME_ACTION_SEARCH))
        assertTrue(usesEditorAction(TYPE_CLASS_TEXT, IME_ACTION_NEXT))
    }

    @Test fun toolbarPreservesOnlyValidOrdersForEachMode() {
        val idle = BarMode.IDLE
        val recording = BarMode.RECORDING
        assertEquals(listOf(BarKey.KEYBOARD, BarKey.DELETE, BarKey.ENTER, BarKey.SETTINGS), idle.decode(null))
        assertEquals(listOf(BarKey.SPACE, BarKey.DELETE, BarKey.SEND, BarKey.CANCEL), recording.decode(null))
        assertEquals(idle.defaults.reversed(), idle.decode("SETTINGS,ENTER,DELETE,KEYBOARD"))
        assertEquals(BarKey.SEND, recording.decode("SEND,DELETE,SPACE,CANCEL").first())
        assertEquals(idle.defaults, idle.decode("KEYBOARD,DELETE,DELETE,UNKNOWN"))
        assertEquals(recording.defaults, recording.decode("SEND,CANCEL,KEYBOARD,EMPTY"))
        assertEquals(recording.defaults, recording.decode("EMPTY,CANCEL,SEND"))
    }

    @Test fun setupSkipsCompletedStepsAndHandlesRevocation() {
        assertEquals(SetupStep.SERVICE, SetupStep.next(false, false, false, false))
        assertEquals(SetupStep.MICROPHONE, SetupStep.next(false, false, true, false))
        assertEquals(SetupStep.SERVICE, SetupStep.next(true, false, false, false))
        assertEquals(SetupStep.SERVICE, SetupStep.next(true, true, false, false))
        assertEquals(SetupStep.SELECT, SetupStep.next(true, true, true, false))
        assertEquals(SetupStep.READY, SetupStep.next(true, true, true, true))
        assertEquals(SetupStep.SERVICE, SetupStep.next(true, true, false, true))
        assertEquals(SetupStep.MICROPHONE, SetupStep.next(false, true, true, true))
        assertEquals(SetupStep.ENABLE, SetupStep.next(true, false, true, false))
    }

    @Test fun cancelInterruptsBlockedUploadAndDoesNotWaitForReadTimeout() {
        val server = MockWebServer()
        val stopped = CountDownLatch(1)
        val next = CountDownLatch(1)
        try {
            server.start(java.net.InetAddress.getLoopbackAddress(), 0)
            server.enqueue(MockResponse().setSocketPolicy(okhttp3.mockwebserver.SocketPolicy.NO_RESPONSE))
            RequestWorker().use { worker ->
                worker.execute { exchange ->
                    val failure = runCatching {
                        Provider.Groq.send(server.url("/slow").toString(), byteArrayOf(1), "",
                            Vocabulary("", ""), ModelChoice("test"), exchange)
                    }.exceptionOrNull()
                    if (exchange.cancelled && failure != null) stopped.countDown()
                }
                assertNotNull(server.takeRequest(4, TimeUnit.SECONDS))
                worker.cancel()
                worker.execute { next.countDown() }
                assertTrue(stopped.await(2, TimeUnit.SECONDS))
                assertTrue(next.await(2, TimeUnit.SECONDS))
                assertEquals(1, server.requestCount)
            }
        } finally {
            server.shutdown()
        }
    }

    @Test fun rapidCancellationDropsQueuedWork() {
        val started = CountDownLatch(1)
        val unblock = CountDownLatch(1)
        val finished = CountDownLatch(1)
        val ran = java.util.concurrent.atomic.AtomicInteger()
        RequestWorker().use { worker ->
            worker.execute {
                started.countDown()
                while (unblock.count > 0) {
                    try { unblock.await() } catch (_: InterruptedException) { /* emulate delayed shutdown */ }
                }
            }
            try {
                assertTrue(started.await(2, TimeUnit.SECONDS))
                repeat(1000) {
                    worker.execute { ran.incrementAndGet() }
                    worker.cancel()
                }
                worker.execute { finished.countDown() }
            } finally {
                unblock.countDown()
            }
            assertTrue(finished.await(2, TimeUnit.SECONDS))
            assertEquals(0, ran.get())
        }
    }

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
            val url = server.url("/openapi.json").toString()
            ModelCatalog.read(url, Provider.ElevenLabs, "")
            val request = server.takeRequest()
            assertNull(request.getHeader("Authorization"))
            assertNull(request.getHeader("xi-api-key"))
        } finally {
            server.shutdown()
        }
    }

    @Test fun selectedModelIsSentInsteadOfPreferredModel() {
        for ((provider, id) in listOf(Provider.OpenAI to "whisper-1", Provider.ElevenLabs to "scribe_v2",
            Provider.Groq to "whisper-large-v3")) {
            val output = ByteArrayOutputStream()
            provider.writeBody(output, "test", byteArrayOf(), Vocabulary("", ""), ModelChoice(id, false))
            val body = output.toString("UTF-8")
            assertTrue(body.contains("\r\n\r\n$id\r\n"))
            assertFalse(body.contains(provider.preferred))
            if (provider == Provider.ElevenLabs) assertTrue(body.contains("no_verbatim\"\r\n\r\nfalse"))
        }
    }
    @Test fun sendToLoopbackAndHandleProviderResponses() {
        val server = MockWebServer()
        val audio = byteArrayOf(1, 2, 3, 4)
        val words = Vocabulary("Givoice", "지보이스 => Givoice")
        try {
            server.start(java.net.InetAddress.getLoopbackAddress(), 0)
            for (provider in Provider.entries) {
                fun send(status: Int): String {
                    server.enqueue(MockResponse().setResponseCode(status).setBody("""{"text":"  지보이스 테스트  "}"""))
                    val url = server.url("/$provider").toString()
                    return provider.send(url, audio, "", words, ModelChoice(provider.preferred))
                }
                assertEquals("Givoice 테스트", words.applyTo(send(200), provider))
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
        val bytes = byteArrayOf(0, 13, 10, -1, 0)
        for (provider in Provider.entries) {
            val output = ByteArrayOutputStream()
            provider.writeBody(output, "test", bytes, Vocabulary("Givoice\nCodex", ""), ModelChoice(provider.preferred))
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
            assertFalse(body.contains("tag_audio_events"))
            assertTrue(body.contains("name=\"$language\"\r\n\r\nko\r\n"))
            if (provider == Provider.ElevenLabs) {
                assertEquals(2, body.split("name=\"keyterms\"").size - 1)
                assertFalse(body.contains("name=\"prompt\""))
            } else {
                assertTrue(output.toString("UTF-8").contains("고유명사 표기 참고: Givoice, Codex"))
            }
            assertTrue(body.endsWith("\r\n\r\n" + String(bytes, Charsets.ISO_8859_1) + "\r\n--test--\r\n"))
        }
    }

    @Test fun vocabularyIsLiteralOrderedAndSkipsPromptEcho() {
        val words = Vocabulary(" Givoice \n\nGivoice\nCodex", "지보이스 => Givoice\nGivoice. -> 완료\n삭제 =>")
        assertEquals(listOf("Givoice", "Codex"), words.terms)
        assertEquals("완료 Givoice! ", words.applyTo("지보이스. 지보이스! 삭제", Provider.Groq))
        assertEquals("", words.applyTo(words.prompt + "。", Provider.Groq))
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
