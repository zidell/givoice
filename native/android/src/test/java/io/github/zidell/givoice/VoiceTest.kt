package io.github.zidell.givoice

import android.text.InputType.*
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File

class VoiceTest {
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
        val audio = File.createTempFile("sample", ".m4a")
        try {
            val bytes = byteArrayOf(0, 13, 10, -1, 0)
            audio.writeBytes(bytes)
            for (provider in Provider.entries) {
                val output = ByteArrayOutputStream()
                provider.writeBody(output, "test", audio)
                val body = output.toString("ISO-8859-1")
                val model = if (provider == Provider.ElevenLabs) "model_id" else "model"
                val language = if (provider == Provider.ElevenLabs) "language_code" else "language"
                assertTrue(body.contains("name=\"$model\"\r\n\r\n" + provider.model + "\r\n"))
                assertTrue(body.contains("name=\"$language\"\r\n\r\nko\r\n"))
                assertTrue(body.endsWith("\r\n\r\n" + String(bytes, Charsets.ISO_8859_1) + "\r\n--test--\r\n"))
            }
        } finally {
            audio.delete()
        }
    }
}
