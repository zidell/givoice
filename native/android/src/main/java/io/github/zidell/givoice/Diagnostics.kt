package io.github.zidell.givoice

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit

import android.util.Base64
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import org.json.JSONObject

// The event log only contains these codes. Speech details are encrypted separately.
internal enum class Event {
    MIC_DENIED, NO_KEY, START, STOP, TIME_LIMIT, SCREEN_OFF,
    DELETE_SELECTION, DELETE_TEXT, DELETE_KEY, DELETE_DISCONNECTED,
    CANCEL, AUDIO_ERROR, QUIET, REQUEST, AUTH, LIMIT, SERVER, NETWORK, FAILED,
    STT_RESULT, EMPTY, INPUT, INPUT_FAILED, SEND, SEND_FAILED, HOLD, BUTTON, ENTER,
    EDITOR_ACTION, ENTER_BUSY, ENTER_MISSING, PICKER, RETURN_FAILED, RETURN_EXPIRED,
    SWITCH, RETURN, FOCUS, LOST, CRASH, NATIVE, ANR, MEMORY
}

internal data class Entry(val time: Long, val event: Event)

// Check before queuing disk work, including during held-key repeats.
internal class EventThrottle {
    private val nextAllowed = java.util.EnumMap<Event, Long>(Event::class.java)
    fun accept(event: Event, now: Long): Boolean {
        if (now < (nextAllowed[event] ?: 0L)) return false
        nextAllowed[event] = now + 5 * 60_000L
        return true
    }
}

internal object Diagnostics {
    const val DAY = 86_400_000L
    const val MAX = 128
    private val executor = ThreadPoolExecutor(0, 1, 15, TimeUnit.SECONDS, LinkedBlockingQueue())

    internal fun recent(raw: String, now: Long): List<Entry> = raw.lineSequence().mapNotNull { line ->
        val time = line.substringBefore(' ').toLongOrNull() ?: return@mapNotNull null
        if (time <= now - DAY || time > now) return@mapNotNull null
        val name = line.substringAfter(' ', "")
        Event.entries.firstOrNull { it.name == name }?.let { Entry(time, it) }
    }.toList().takeLast(MAX)

    internal fun failure(error: Throwable) = when (error) {
        is ServiceFailure -> when (error.status) {
            401, 403 -> Event.AUTH
            429 -> Event.LIMIT
            in 500..599 -> Event.SERVER
            else -> Event.FAILED
        }
        is java.io.IOException -> Event.NETWORK
        else -> Event.FAILED
    }

    internal fun exit(reason: Int) = when (reason) {
        ApplicationExitInfo.REASON_CRASH -> Event.CRASH
        ApplicationExitInfo.REASON_CRASH_NATIVE -> Event.NATIVE
        ApplicationExitInfo.REASON_ANR -> Event.ANR
        ApplicationExitInfo.REASON_LOW_MEMORY -> Event.MEMORY
        else -> null
    }

    // Bound both storage and the size of a percent-encoded mailto URI.
    private const val MAX_DETAILS = 16
    private const val KEY_ALIAS = "givoice.voice_diagnostics"
    private const val PREFIX = "speech."

    internal fun detail(raw: String, replaced: String): String {
        fun quote(text: String): String {
            val end = text.offsetByCodePoints(0, minOf(512, text.codePointCount(0, text.length)))
            return JSONObject.quote(text.take(end) + if (end < text.length) "…" else "")
        }
        return "raw=${quote(raw)} replaced=${quote(replaced)}"
    }

    fun recognition(context: Context, raw: String, replaced: String) {
        val app = context.applicationContext
        val entry = Entry(System.currentTimeMillis(), Event.STT_RESULT)
        executor.execute {
            val encrypted = runCatching {
                val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                cipher.init(Cipher.ENCRYPT_MODE, Preferences(app).storageKey(KEY_ALIAS))
                cipher.updateAAD(entry.time.toString().toByteArray())
                val bytes = cipher.iv + cipher.doFinal(detail(raw, replaced).toByteArray())
                Base64.encodeToString(bytes, Base64.NO_WRAP)
            }.getOrNull()
            runCatching { update(app, entry, encrypted) }
        }
    }

    private fun update(app: Context, entry: Entry? = null, encrypted: String? = null): List<Entry> {
        val store = app.getSharedPreferences("diagnostics", Context.MODE_PRIVATE)
        val raw = store.getString("events", "").orEmpty()
        val now = System.currentTimeMillis()
        val items = recent(raw, now).toMutableList()
        if (entry != null && entry.time > now - DAY && entry.time <= now) items.add(entry)
        val kept = items.takeLast(MAX)
        val encoded = kept.joinToString("\n") { "${it.time} ${it.event.name}" }
        if (encoded != raw || encrypted != null || entry == null) {
            val edit = store.edit().putString("events", encoded)
            val retain = kept.filter { it.event == Event.STT_RESULT }.takeLast(MAX_DETAILS)
                .map { PREFIX + it.time }.toSet()
            for (key in store.all.keys) if (key.startsWith(PREFIX) && key !in retain) edit.remove(key)
            if (entry != null && encrypted != null && PREFIX + entry.time in retain)
                edit.putString(PREFIX + entry.time, encrypted)
            edit.apply()
        }
        return kept
    }

    fun record(context: Context, event: Event? = null) {
        val app = context.applicationContext
        val entry = event?.let { Entry(System.currentTimeMillis(), it) }
        executor.execute { runCatching { update(app, entry) } }
    }

    data class Snapshot(val now: Long, val entries: List<Entry>?, val exits: List<Entry>?) {
        fun log(hours: Int, details: Map<Long, String> = emptyMap()): String = buildString {
            require(hours == 1 || hours == 6 || hours == 24)
            val cutoff = now - hours * 3_600_000L
            val all = (entries.orEmpty() + exits.orEmpty())
                .filter { it.time > cutoff && it.time <= now }.sortedByDescending { it.time }
            appendLine("window=${hours}h events=${all.size} order=desc")
            if (entries == null) appendLine("error=EVENTS_UNAVAILABLE")
            if (exits == null) appendLine("error=EXITS_UNAVAILABLE")
            val format = DateTimeFormatter.ofPattern("MM-dd HH:mm:ss", java.util.Locale.ROOT)
                .withZone(ZoneId.systemDefault())
            for (item in all) {
                append("[${format.format(Instant.ofEpochMilli(item.time))}] event=${item.event.name}")
                if (item.event == Event.STT_RESULT) details[item.time]?.let { append(" $it") }
                appendLine()
            }
        }.trimEnd()

        fun report(hours: Int, details: Map<Long, String> = emptyMap()) = "app=Givoice version=${BuildConfig.VERSION_NAME} build=${BuildConfig.VERSION_CODE}\n" +
            "android=${Build.VERSION.RELEASE} api=${Build.VERSION.SDK_INT} model=${Build.MODEL}\n" + log(hours, details)
    }

    fun withSpeech(context: Context, snapshot: Snapshot, hours: Int, result: (String) -> Unit) {
        val app = context.applicationContext
        executor.execute {
            val store = app.getSharedPreferences("diagnostics", Context.MODE_PRIVATE)
            val cutoff = maxOf(System.currentTimeMillis() - DAY, snapshot.now - hours * 3_600_000L)
            val key by lazy { Preferences(app).storageKey(KEY_ALIAS) }
            val details = mutableMapOf<Long, String>()
            for (item in snapshot.entries.orEmpty()) {
                if (item.event != Event.STT_RESULT || item.time <= cutoff) continue
                val data = store.getString(PREFIX + item.time, null) ?: continue
                details[item.time] = runCatching {
                    val bytes = Base64.decode(data, Base64.NO_WRAP)
                    val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                    cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, bytes, 0, 12))
                    cipher.updateAAD(item.time.toString().toByteArray())
                    String(cipher.doFinal(bytes, 12, bytes.size - 12), Charsets.UTF_8)
                }.getOrDefault("error=DETAIL_UNAVAILABLE")
            }
            val report = snapshot.report(hours, details)
            Handler(Looper.getMainLooper()).post { result(report) }
        }
    }

    fun preview(context: Context, result: (Snapshot) -> Unit) {
        val app = context.applicationContext
        executor.execute {
            val now = System.currentTimeMillis()
            val entries = runCatching { update(app) }.getOrNull()
            val exits = runCatching {
                app.getSystemService(ActivityManager::class.java)!!
                    .getHistoricalProcessExitReasons(app.packageName, 0, 32).mapNotNull { info ->
                        if (info.timestamp <= now - DAY || info.timestamp > now) null
                        else exit(info.reason)?.let { Entry(info.timestamp, it) }
                    }
            }.getOrNull()
            Handler(Looper.getMainLooper()).post { result(Snapshot(now, entries, exits)) }
        }
    }
}
