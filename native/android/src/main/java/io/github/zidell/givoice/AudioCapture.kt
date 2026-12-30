package io.github.zidell.givoice

import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import java.io.Closeable
import java.util.concurrent.FutureTask

// Confined to the capture thread. Never expose the native handle to the UI.
internal class AudioStream : Closeable {
    companion object {
        init { System.loadLibrary("givoice_audio") }
    }

    private external fun create(): Long
    private external fun push(handle: Long, pcm: ShortArray, count: Int, levels: DoubleArray): Boolean
    private external fun finish(handle: Long): ByteArray?
    private external fun quietTailStart(handle: Long): Double
    fun quietTail() = quietTailStart(handle)
    private external fun destroy(handle: Long)

    private var handle = create().also { check(it != 0L) }
    val bands = DoubleArray(5)

    fun append(pcm: ShortArray, count: Int) {
        check(handle != 0L && push(handle, pcm, count, bands))
    }

    fun finish(): ByteArray {
        check(handle != 0L)
        return checkNotNull(finish(handle))
    }

    override fun close() {
        if (handle != 0L) destroy(handle)
        handle = 0
    }
}

internal class AudioCapture(val live: LiveSession? = null) {
    private val levels = DoubleArray(5)
    @Volatile private var stopped = false
    @Volatile private var cancelled = false
    private lateinit var device: AudioRecord
    private val result = FutureTask {
        try {
            AudioStream().use { stream ->
                val pcm = ShortArray(320)
                while (!stopped) {
                    val count = device.read(pcm, 0, pcm.size)
                    if (count <= 0 && stopped) break
                    check(count > 0)
                    live?.push(pcm, count)
                    stream.append(pcm, count)
                    synchronized(levels) { stream.bands.copyInto(levels) }
                }
                if (cancelled) byteArrayOf() else {
                    live?.finish(stream.quietTail())
                    stream.finish()
                }
            }
        } finally {
            synchronized(this) { device.release() }
        }
    }

    fun spectrum(): DoubleArray = synchronized(levels) { levels.copyOf() }
    val failed get() = !stopped && result.isDone

    @SuppressLint("MissingPermission") // VoiceIme checks RECORD_AUDIO before starting.
    fun start() {
        val minimum = AudioRecord.getMinBufferSize(16000, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
        check(minimum > 0)
        device = AudioRecord.Builder()
            .setAudioSource(MediaRecorder.AudioSource.MIC)
            .setAudioFormat(AudioFormat.Builder().setSampleRate(16000)
                .setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
            .setBufferSizeInBytes(maxOf(minimum, 6400))
            .build()
        try {
            device.startRecording()
            check(device.recordingState == AudioRecord.RECORDSTATE_RECORDING)
            Thread(result, "Givoice audio").start()
        } catch (error: Throwable) {
            device.release()
            throw error
        }
    }

    @Synchronized
    fun stop(cancel: Boolean = false): FutureTask<ByteArray> {
        cancelled = cancel
        if (cancel) live?.cancel()
        stopped = true
        if (device.recordingState == AudioRecord.RECORDSTATE_RECORDING) device.stop()
        return result
    }
}
