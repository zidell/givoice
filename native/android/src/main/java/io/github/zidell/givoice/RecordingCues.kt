package io.github.zidell.givoice

import android.content.Context
import android.media.AudioAttributes
import android.media.SoundPool
import android.os.SystemClock

internal class RecordingCues(context: Context) {
    companion object {
        const val DEFAULT_VOLUME = 80
    }
    private val prefs = Preferences(context).data
    private val pool = SoundPool.Builder().setMaxStreams(1).setAudioAttributes(
        AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
            .build()
    ).build()
    private val loaded = mutableSetOf<Int>()
    private var pending = 0
    private var requestedAt = 0L
    private var stream = 0

    init {
        pool.setOnLoadCompleteListener { _, sample, status ->
            if (status == 0) loaded.add(sample)
            if (pending == sample) {
                pending = 0
                if (status == 0 && SystemClock.uptimeMillis() - requestedAt < 250) play(sample)
            }
        }
    }

    private val start = pool.load(context, R.raw.recording_start, 1)
    private val stop = pool.load(context, R.raw.recording_stop, 1)
    private val next = pool.load(context, R.raw.recording_space, 1)

    fun started() = play(start)
    fun finished(continuous: Boolean) = play(if (continuous) next else stop)

    private fun play(sample: Int) {
        val gain = prefs.getInt("cue_volume", DEFAULT_VOLUME).coerceIn(0, 100) / 100f
        pending = 0
        if (gain == 0f) {
            if (stream != 0) pool.stop(stream)
            stream = 0
        } else if (sample in loaded) {
            stream = pool.play(sample, gain, gain, 1, 0, 1f)
        } else {
            pending = sample
            requestedAt = SystemClock.uptimeMillis()
        }
    }

    fun release() {
        pending = 0
        pool.setOnLoadCompleteListener(null)
        pool.release()
    }
}
