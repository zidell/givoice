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

// Only these codes can reach disk. Never accept user strings, exception messages or editor data.
internal enum class Event(val description: String) {
    MIC_DENIED("마이크 권한 없음"), NO_KEY("키 미설정"), START("녹음 시작"), STOP("녹음 종료"),
    TIME_LIMIT("최대 녹음 시간 도달"),
    SCREEN_OFF("화면 꺼짐으로 취소"),
    DELETE_SELECTION("선택 영역 삭제 요청"), DELETE_TEXT("커서 앞 문자 삭제 요청"),
    DELETE_KEY("백스페이스 키 요청"), DELETE_DISCONNECTED("삭제 시 입력 연결 없음"),
    CANCEL("진행 중 작업 취소"), AUDIO_ERROR("녹음 처리 실패"), QUIET("말소리 없음"),
    REQUEST("인식 요청"), AUTH("인증 또는 권한 오류"), LIMIT("사용 한도 초과"),
    SERVER("서비스 서버 오류"), NETWORK("통신 오류"), FAILED("인식 실패"),
    EMPTY("인식 결과 없음"), INPUT("입력 요청 수락"), INPUT_FAILED("입력 요청 실패"),
    SEND("표준 전송 요청 수락"), SEND_FAILED("전송 요청 거절"), HOLD("전송 보류"),
    BUTTON("전송 버튼 요청 수락"), ENTER("엔터 키 요청"),
    EDITOR_ACTION("앱 기본 입력 동작 요청"), ENTER_BUSY("처리 중 엔터 보류"),
    ENTER_MISSING("엔터 시 입력 연결 없음"), PICKER("키보드 선택창 표시 요청"),
    RETURN_FAILED("복귀 요청 거절"), RETURN_EXPIRED("복귀 후 입력칸 연결 지연"),
    SWITCH("일반 키보드 전환 요청"), RETURN("마이크 복귀 요청"),
    FOCUS("입력칸 확인"), LOST("입력칸 확인 실패"),
    CRASH("앱 비정상 종료"), NATIVE("네이티브 비정상 종료"),
    ANR("응답 없음으로 종료"), MEMORY("메모리 부족으로 종료")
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

    private fun update(app: Context, entry: Entry? = null): List<Entry> {
        val store = app.getSharedPreferences("diagnostics", Context.MODE_PRIVATE)
        val raw = store.getString("events", "").orEmpty()
        val now = System.currentTimeMillis()
        val items = recent(raw, now).toMutableList()
        if (entry != null && entry.time > now - DAY && entry.time <= now) items.add(entry)
        val kept = items.takeLast(MAX)
        val encoded = kept.joinToString("\n") { "${it.time} ${it.event.name}" }
        if (encoded != raw) store.edit().putString("events", encoded).apply()
        return kept
    }

    fun record(context: Context, event: Event? = null) {
        val app = context.applicationContext
        val entry = event?.let { Entry(System.currentTimeMillis(), it) }
        executor.execute { runCatching { update(app, entry) } }
    }

    fun preview(context: Context, result: (String) -> Unit) {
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
            val format = DateTimeFormatter.ofPattern("MM-dd HH:mm:ss").withZone(ZoneId.systemDefault())
            val report = buildString {
                appendLine("Givoice ${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})")
                appendLine("Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT}) · ${Build.MODEL}")
                appendLine("최근 24시간 · 최신순")
                if (entries == null) appendLine("동작 기록 조회 실패")
                if (exits == null) appendLine("종료 기록 조회 실패")
                val all = (entries.orEmpty() + exits.orEmpty()).sortedByDescending { it.time }
                if (all.isEmpty()) appendLine("표시할 기록 없음")
                for (item in all) {
                    appendLine("${format.format(Instant.ofEpochMilli(item.time))}  ${item.event.description}")
                }
            }.trimEnd()
            Handler(Looper.getMainLooper()).post { result(report) }
        }
    }
}
