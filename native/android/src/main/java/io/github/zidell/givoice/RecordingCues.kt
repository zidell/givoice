package io.github.zidell.givoice

import android.content.Context
import android.media.AudioAttributes
import android.media.SoundPool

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
    private val start = pool.load(context, R.raw.recording_start, 1)
    private val stop = pool.load(context, R.raw.recording_stop, 1)
    private val next = pool.load(context, R.raw.recording_space, 1)

    fun started() = play(start)
    fun finished(continuous: Boolean) = play(if (continuous) next else stop)

    private fun play(sample: Int) {
        val gain = prefs.getInt("cue_volume", DEFAULT_VOLUME).coerceIn(0, 100) / 100f
        if (gain > 0) pool.play(sample, gain, gain, 1, 0, 1f)
    }

    fun release() = pool.release()
}
