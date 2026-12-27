package io.github.zidell.givoice

import android.app.Activity
import android.app.Instrumentation
import android.os.Bundle
import android.os.Debug
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.sin
import kotlin.random.Random

// Runs in the test APK, without opening the microphone or a network connection.
class AudioChecks : Instrumentation() {
    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        start()
    }

    private fun encode(samples: ShortArray) = AudioStream().use { stream ->
        val frame = ShortArray(320)
        for (start in samples.indices step frame.size) {
            val count = minOf(frame.size, samples.size - start)
            samples.copyInto(frame, 0, start, start + count)
            stream.append(frame, count)
        }
        stream.finish()
    }

    override fun onStart() {
        val result = Bundle()
        val check = runCatching {
            check(encode(ShortArray(15999)).isNotEmpty())
            check(encode(ShortArray(16000)).isEmpty())
            val random = Random(72)
            val noise = ShortArray(48000) { random.nextInt(-64, 65).toShort() }
            check(encode(noise).isEmpty())
            AudioStream().use { stream ->
                val tone = ShortArray(320) { (3000 * sin(2 * Math.PI * 700 * it / 16000)).toInt().toShort() }
                repeat(10) { stream.append(tone, tone.size) }
                check(stream.bands[2] > 0.5 && stream.bands[2] == stream.bands.max())
            }
            val wav = context.assets.open("speech16.wav").use { it.readBytes() }
            val offset = wav.toString(Charsets.ISO_8859_1).indexOf("data") + 8
            check(offset > 8)
            val pcm = ByteBuffer.wrap(wav, offset, wav.size - offset).order(ByteOrder.LITTLE_ENDIAN)
            val speech = ShortArray(pcm.remaining() / 2) { pcm.short }
            val quiet = ShortArray(speech.size) { (speech[it] / 10).toShort() }
            check(encode(quiet).isNotEmpty())
            val mixed = noise + quiet + noise
            val start = Debug.threadCpuTimeNanos()
            val webm = encode(mixed)
            val cost = (Debug.threadCpuTimeNanos() - start) / 1000000
            check(webm.take(4) == listOf<Byte>(0x1a, 0x45, 0xdf.toByte(), 0xa3.toByte()))
            result.putString("summary", "PASS short, silence, noise, FFT, quiet speech, mixed; " +
                "audioMs=${mixed.size / 16} cpuMs=$cost webmBytes=${webm.size}")
        }
        check.exceptionOrNull()?.let { result.putString("failure", it.stackTraceToString()) }
        finish(if (check.isSuccess) Activity.RESULT_OK else Activity.RESULT_CANCELED, result)
    }
}
