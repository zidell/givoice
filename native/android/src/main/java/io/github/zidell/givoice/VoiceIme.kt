package io.github.zidell.givoice

import android.Manifest
import android.content.BroadcastReceiver
import android.content.Context
import android.content.IntentFilter
import android.content.Intent
import android.os.PowerManager
import android.content.pm.PackageManager
import android.graphics.Color
import android.inputmethodservice.InputMethodService
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.Toast
import java.util.concurrent.Future

internal fun View.lightTick() {
    val tick = if (Build.VERSION.SDK_INT >= 34) HapticFeedbackConstants.SEGMENT_FREQUENT_TICK
        else HapticFeedbackConstants.CLOCK_TICK
    performHapticFeedback(tick)
}

internal fun password(type: Int): Boolean {
    val variant = type and InputType.TYPE_MASK_VARIATION
    return when (type and InputType.TYPE_MASK_CLASS) {
        InputType.TYPE_CLASS_NUMBER -> variant == InputType.TYPE_NUMBER_VARIATION_PASSWORD
        InputType.TYPE_CLASS_TEXT -> variant in listOf(InputType.TYPE_TEXT_VARIATION_PASSWORD,
            InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD, InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD)
        else -> false
    }
}

internal fun spacedText(before: CharSequence?, text: String): String =
    if (before?.lastOrNull()?.isWhitespace() == false && text.firstOrNull()?.isWhitespace() == false)
        " $text" else text

internal fun autoSendDelayMs(standardSend: Boolean): Long = if (standardSend) 250L else 180L

internal fun usesEditorAction(type: Int, options: Int): Boolean =
    type and InputType.TYPE_MASK_CLASS != InputType.TYPE_NULL &&
        options and EditorInfo.IME_FLAG_NO_ENTER_ACTION == 0 &&
        (options and EditorInfo.IME_MASK_ACTION) in EditorInfo.IME_ACTION_GO..EditorInfo.IME_ACTION_PREVIOUS

class VoiceIme : InputMethodService() {
    private val main = Handler(Looper.getMainLooper())
    private val worker = RequestWorker()
    private val power by lazy { requireNotNull(getSystemService(PowerManager::class.java)) }
    private val screen = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action == Intent.ACTION_SCREEN_OFF) abort()
        }
    }
    private val prefs by lazy { Preferences(this) }
    private lateinit var cues: RecordingCues

    override fun onCreate() {
        super.onCreate()
        Diagnostics.record(this)
        cues = RecordingCues(this)
        val filter = IntentFilter(Intent.ACTION_SCREEN_OFF)
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(screen, filter, Context.RECEIVER_NOT_EXPORTED)
        else registerReceiver(screen, filter)
        // Remove orphaned cache entries from versions that wrote audio to disk.
        val directory = cacheDir
        Thread({
            directory.listFiles()?.filter { it.name.matches(Regex("voice-[0-9]+[.](webm|m4a)")) }
                ?.forEach { it.delete() }
        }, "Givoice cache cleanup").start()
    }
    private val imm by lazy { requireNotNull(getSystemService(InputMethodManager::class.java)) }
    private lateinit var mic: RecordButton
    private lateinit var bar: VoiceBar
    private lateinit var controls: Map<BarKey, Button>
    private lateinit var cancel: Button
    private lateinit var enter: Button
    private lateinit var backspace: BackspaceButton
    private val keyLog = EventThrottle()
    private var recorder: AudioCapture? = null
    private var live: LiveSession? = null
    private var liveInput: android.view.inputmethod.InputConnection? = null
    private var resumeLive = false
    private var liveRevision = 0
    private var finishing = false
    private var editCount = 0
    private var busy = false
    private var offline = false
    private data class Request(
        val provider: Provider, val words: Vocabulary, val local: Boolean,
        val model: ModelChoice, val autoSend: Boolean, val encoded: Future<ByteArray>,
        val stream: LiveSession? = null, val fileRetry: Boolean = false
    )
    private val waiting = ArrayDeque<Request>()
    private var pending: Request? = null
    private var heldResult: String? = null
    @Volatile private var generation = 0
    private val timeout = Runnable {
        if (recorder != null && power.isInteractive) {
            Diagnostics.record(this, Event.TIME_LIMIT)
            message("최대 녹음 시간에 도달해 녹음을 마쳤습니다")
        }
        stopRecording(continuous = false)
    }
    private val meter = object : Runnable {
        override fun run() {
            val active = recorder ?: return
            if (active.failed) {
                Diagnostics.record(this@VoiceIme, Event.AUDIO_ERROR)
                abort()
                message("녹음 처리 실패 · 음성을 전송하지 않았습니다")
                return
            }
            mic.sample(active.spectrum())
            main.postDelayed(this, 80)
        }
    }

    override fun onEvaluateFullscreenMode() = false

    override fun onCreateInputView(): View {
        val gap = (6 * resources.displayMetrics.density).toInt()
        val vertical = (12 * resources.displayMetrics.density).toInt()
        bar = VoiceBar(this).apply {
            setOnApplyWindowInsetsListener { view, insets ->
                val nav = (view.rootWindowInsets ?: insets)
                    .getInsetsIgnoringVisibility(android.view.WindowInsets.Type.navigationBars())
                view.setPadding(gap + nav.left, vertical, gap + nav.right, vertical + nav.bottom)
                insets
            }
        }
        fun key(control: Button = Button(this), action: () -> Unit): Button =
            control.apply {
                textSize = 18f
                setTextColor(Color.WHITE)
                setPadding(0, 0, 0, 0)
                setBackgroundColor(Color.TRANSPARENT)
                setOnClickListener {
                    lightTick()
                    action()
                }
            }
        val keyboard = key { switchKeyboard() }.apply { showKey(BarKey.KEYBOARD) }
        keyboard.setOnLongClickListener {
            imm.showInputMethodPicker()
            true
        }
        cancel = key {
            if (recorder != null || busy || pending != null || heldResult != null) {
                abort()
            } else {
                cancelReturn()
                startActivity(Intent(this, SettingsActivity::class.java)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP))
            }
        }
        mic = bar.mic
        mic.isSoundEffectsEnabled = false
        key(mic) {
            cancelReturn()
            val retry = pending
            when {
                recorder != null -> finishRecording()
                busy -> Unit
                heldResult != null -> copyHeldResult()
                retry != null -> submit(retry)
                else -> startRecording()
            }
        }
        mic.begin = { mic.performClick(); recorder != null }
        mic.cancelRecording = ::abort
        backspace = BackspaceButton(this).apply { showKey(BarKey.DELETE) }
        key(backspace) {
            live?.draft?.userEdit()
            editCount++
            logKey(deleteOne())
        }
        enter = key {
            if (recorder != null) {
                finishRecording(continuous = true)
            } else if (busy) {
                logKey(Event.ENTER_BUSY)
                message("처리 중이라 엔터를 보내지 않았습니다")
            } else pressEnter(automatic = false)
        }
        controls = mapOf(BarKey.KEYBOARD to keyboard, BarKey.DELETE to backspace,
            BarKey.SETTINGS to cancel, BarKey.ENTER to enter, BarKey.CANCEL to cancel, BarKey.SEND to enter)
        render()
        return bar
    }

    private fun logKey(event: Event) {
        if (keyLog.accept(event, android.os.SystemClock.elapsedRealtime())) Diagnostics.record(this, event)
    }

    private fun deleteOne(): Event {
        val input = currentInputConnection ?: return Event.DELETE_DISCONNECTED
        if (!input.getSelectedText(0).isNullOrEmpty()) {
            input.commitText("", 1)
            return Event.DELETE_SELECTION
        }
        // Terminals can keep the visible line outside the IME's editable buffer.
        val before = input.getTextBeforeCursor(2, 0)
        if (before.isNullOrEmpty()) {
            sendDownUpKeyEvents(KeyEvent.KEYCODE_DEL)
            return Event.DELETE_KEY
        }
        val units = Character.charCount(Character.codePointBefore(before, before.length))
        input.deleteSurroundingText(units, 0)
        return Event.DELETE_TEXT
    }

    private fun supportsSend(): Boolean =
        (currentInputEditorInfo?.imeOptions ?: 0) and EditorInfo.IME_MASK_ACTION == EditorInfo.IME_ACTION_SEND

    private fun chatPackage(): String? {
        val info = currentInputEditorInfo ?: return null
        if (supportsSend() || password(info.inputType) ||
            info.inputType and InputType.TYPE_MASK_CLASS != InputType.TYPE_CLASS_TEXT ||
            info.imeOptions and EditorInfo.IME_MASK_ACTION == EditorInfo.IME_ACTION_SEARCH ||
            (info.inputType and InputType.TYPE_TEXT_FLAG_MULTI_LINE == 0 &&
                info.inputType and InputType.TYPE_MASK_VARIATION != InputType.TYPE_TEXT_VARIATION_SHORT_MESSAGE))
            return null
        return info.packageName
    }

    private fun pressEnter(automatic: Boolean) {
        val info = currentInputEditorInfo
        if (info == null || currentInputConnection == null) {
            logKey(Event.ENTER_MISSING)
            message("입력칸을 다시 선택하세요")
            return
        }
        val chat = if (!automatic && prefs.data.getBoolean("auto_send", false)) chatPackage() else null
        if (chat != null) {
            val result = runCatching {
                val field = ChatSend.focused(chat) ?: return@runCatching ChatSend.Result.NO_BUTTON
                ChatSend.click(chat, field, null)
            }.getOrDefault(ChatSend.Result.HOLD)
            trackSend(result)
            if (result == ChatSend.Result.HOLD) message("전송 보류 · 앱에서 직접 보내세요")
            if (result != ChatSend.Result.NO_BUTTON) return
        }
        when {
            supportsSend() -> {
                // Dispatch once. An accepted command does not confirm delivery.
                val accepted = currentInputConnection?.performEditorAction(EditorInfo.IME_ACTION_SEND) == true
                Diagnostics.record(this, if (accepted) Event.SEND else Event.SEND_FAILED)
                if (!accepted)
                    message("전송 요청 실패 · 앱의 전송 버튼을 사용하세요")
            }
            !automatic && usesEditorAction(info.inputType, info.imeOptions) && sendDefaultEditorAction(true) ->
                logKey(Event.EDITOR_ACTION)
            else -> {
                if (automatic) Diagnostics.record(this, Event.ENTER) else logKey(Event.ENTER)
                sendDownUpKeyEvents(KeyEvent.KEYCODE_ENTER)
            }
        }
    }

    private fun trackSend(result: ChatSend.Result) {
        when (result) {
            ChatSend.Result.REQUESTED -> Diagnostics.record(this, Event.BUTTON)
            ChatSend.Result.HOLD -> Diagnostics.record(this, Event.HOLD)
            ChatSend.Result.NO_BUTTON -> Unit
        }
    }

    private fun copyHeldResult() {
        val text = heldResult ?: return
        if (!power.isInteractive || !isInputViewShown || password(currentInputEditorInfo?.inputType ?: return)) return
        val clip = android.content.ClipData.newPlainText("Givoice", text)
        clip.description.extras = android.os.PersistableBundle().apply {
            putBoolean("android.content.extra.IS_SENSITIVE", true)
        }
        runCatching { getSystemService(android.content.ClipboardManager::class.java).setPrimaryClip(clip) }
            .onFailure { message("복사 실패 · 다시 시도하세요") }
            .onSuccess { heldResult = null; render(); message("최종 전사 결과를 복사했습니다") }
    }

    private fun render() {
        if (!::mic.isInitialized) return
        val running = recorder != null
        val mode = if (running) BarMode.RECORDING else BarMode.IDLE
        val order = mode.read(prefs).toMutableList()
        if (running && live != null) {
            val slot = order.indexOf(BarKey.EMPTY)
            if (slot >= 0) order[slot] = BarKey.DELETE
        }
        bar.arrange(order, controls)
        val send = supportsSend()
        enter.showKey(if (running || send) BarKey.SEND else BarKey.ENTER)
        if (send && !running) enter.contentDescription = "전송"
        if (!running) mic.reset()
        mic.text = when {
            password(currentInputEditorInfo?.inputType ?: 0) -> "녹음 잠김"
            running -> mic.elapsedLabel
            busy -> "인식 중…"
            heldResult != null -> "결과 복사"
            pending?.fileRetry == true -> "↻ 일반 전사"
            pending != null -> "↻ 다시 전송"
            else -> "●  녹음"
        }
        mic.contentDescription = if (running) "녹음 완료" else mic.text
        mic.style(running, pending != null || heldResult != null, busy)
        val cancelling = running || busy || pending != null || heldResult != null
        cancel.showKey(if (cancelling) BarKey.CANCEL else BarKey.SETTINGS)
        cancel.contentDescription = when {
            running -> "녹음 취소"
            busy -> "전송 취소"
            heldResult != null -> "보류한 결과 삭제"
            pending != null -> "녹음 삭제"
            else -> "설정"
        }
    }

    private var editorPackage: String? = null
    private var editorId = 0

    override fun onStartInput(attribute: EditorInfo, restarting: Boolean) {
        super.onStartInput(attribute, restarting)
        // A send may restart the same editor while the next utterance is recording.
        if (!restarting || editorPackage != attribute.packageName || editorId != attribute.fieldId ||
            password(attribute.inputType)) abort()
        editorPackage = attribute.packageName
        editorId = attribute.fieldId
    }

    override fun onStartInputView(info: EditorInfo, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        render()
        val field = ReturnService.takeReturn(info.packageName)
        if (password(info.inputType)) switchKeyboard(forPassword = true)
        else if (field != null) {
            val session = generation
            val input = currentInputConnection ?: return
            val pkg = info.packageName
            val id = info.fieldId
            val task = Runnable {
                returnTask = null
                if (generation == session && power.isInteractive && isInputViewShown &&
                    currentInputConnection === input && currentInputEditorInfo?.packageName == pkg &&
                    currentInputEditorInfo?.fieldId == id && !busy && pending == null &&
                    recorder == null && ReturnService.restore(field) && generation == session &&
                    currentInputConnection === input) {
                    Diagnostics.record(this, Event.FOCUS)
                } else Diagnostics.record(this, Event.LOST)
            }
            returnTask = task
            main.postDelayed(task, 350)
        }
    }

    private var returnTask: Runnable? = null
    private fun cancelReturn() {
        returnTask?.let { main.removeCallbacks(it) }
        returnTask = null
    }

    private fun switchKeyboard(forPassword: Boolean = false) {
        abort()
        val choices = typingKeyboards()
        val previous = prefs.data.getString("keyboard", null)
        val target = choices.firstOrNull { it.id == previous } ?: choices.firstOrNull()
        if (target == null) {
            logKey(Event.PICKER)
            imm.showInputMethodPicker()
            return
        }
        ReturnService.followSwitch(target.id, currentInputEditorInfo?.packageName.orEmpty(), forPassword)
        Diagnostics.record(this, Event.SWITCH)
        switchInputMethod(target.id)
    }

    private fun message(text: String) = Toast.makeText(this, text, Toast.LENGTH_SHORT).show()

    private fun writeLive(stream: LiveSession, text: String, confirmed: Boolean): Boolean {
        val input = liveInput ?: return false
        if (live !== stream || currentInputConnection !== input || !isInputViewShown ||
            !power.isInteractive || password(currentInputEditorInfo?.inputType ?: return false)) return false
        val draft = stream.draft
        val before = input.getTextBeforeCursor(draft.written.length.coerceIn(1, 128), 0)?.toString()
        val readable = before != null && (draft.written.isEmpty() || before.endsWith(draft.written.takeLast(128)))
        val terminal = currentInputEditorInfo.inputType == InputType.TYPE_NULL ||
            currentInputEditorInfo.packageName == "com.termux"
        if (!terminal && !draft.edited && !readable && draft.written.isNotEmpty() && before != null)
            return false
        return draft.update(text, confirmed, readable && !terminal) { remove, append, first ->
            if (remove > 128 && input.getTextBeforeCursor(remove, 0)?.toString() != draft.written.takeLast(remove)) return@update false
            if (remove > 0 && (!readable || !input.getSelectedText(0).isNullOrEmpty())) return@update false
            val previousReview = draft.review
            draft.review = true
            input.beginBatchEdit()
            try {
                val success = (remove == 0 || input.deleteSurroundingText(remove, 0)) &&
                    (append.isEmpty() || input.commitText(if (first) spacedText(before, append) else append, 1))
                if (success) draft.review = previousReview
                success
            } finally { input.endBatchEdit() }
        }
    }

    private fun showPartial(stream: LiveSession, value: String, confirmed: Boolean, revision: Int, retry: Int = 0) {
        if (live !== stream || revision != liveRevision || recorder == null) return
        if (runCatching { writeLive(stream, value, confirmed) }.getOrDefault(false)) return
        // Retry a stale editor snapshot only. Never repeat a destructive write.
        if (retry < 3 && !stream.draft.review) {
            main.postDelayed({ showPartial(stream, value, confirmed, revision, retry + 1) }, 60)
        } else if (!stream.draft.review) {
            stream.draft.review = true
            message("입력 확인 보류 · 녹음과 전사는 계속됩니다")
        }
    }

    private fun beginLive(provider: Provider, model: ModelChoice): LiveSession {
        val words = prefs.vocabulary()
        val session = generation
        liveInput = checkNotNull(currentInputConnection)
        lateinit var stream: LiveSession
        stream = LiveSession(provider, model, words) { raw, confirmed ->
            main.post {
                if (live !== stream || generation != session || recorder == null) return@post
                val value = runCatching { words.applyTo(raw, provider, final = false) }.getOrNull()
                if (!value.isNullOrBlank()) showPartial(stream, value, confirmed, ++liveRevision)
            }
        }
        live = stream
        stream.result.whenComplete { _, error ->
            if (error != null) main.post {
                if (live === stream && recorder != null) {
                    message("실시간 연결 끊김 · 녹음은 계속됩니다. 완료 후 일반 전사로 다시 보낼 수 있습니다")
                }
            }
        }
        stream.start(prefs.token(provider))
        return stream
    }

    private fun startRecording(continuous: Boolean = false) {
        if (!power.isInteractive || (busy && !continuous) || recorder != null || password(currentInputEditorInfo?.inputType ?: 0)) return
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            Diagnostics.record(this, Event.MIC_DENIED)
            message("Givoice 설정에서 마이크를 허용하세요")
            return
        }
        offline = BuildConfig.DEBUG && currentInputEditorInfo?.packageName == packageName &&
            currentInputEditorInfo?.privateImeOptions in setOf("Givoice.offline", "Givoice.simulate503")
        if (!offline && !prefs.data.contains(prefs.provider.name)) {
            Diagnostics.record(this, Event.NO_KEY)
            message("Givoice 설정에서 API 키를 저장하세요")
            return
        }
        try {
            // AudioRecord initialization can block the UI thread on a cold microphone.
            if (!continuous) cues.started()
            Diagnostics.record(this, Event.START)
            val provider = prefs.provider
            val model = prefs.model(provider)
            val stream = if (!offline && model.id in provider.liveModels()) beginLive(provider, model) else null
            recorder = AudioCapture(stream).apply { start() }
            main.post(meter)
            main.postDelayed(timeout, prefs.recordingMinutes * 60_000L)
            render()
        } catch (_: Exception) {
            Diagnostics.record(this, Event.AUDIO_ERROR)
            abort()
            message("녹음을 시작하지 못했습니다")
        }
    }

    private fun finishRecording(continuous: Boolean = false) {
        if (recorder == null || finishing) return
        finishing = true
        main.removeCallbacks(timeout)
        main.postDelayed({ stopRecording(continuous) }, 200)
    }

    private fun stopRecording(continuous: Boolean) {
        finishing = false
        val device = recorder ?: return
        if (!power.isInteractive) return abort()
        main.removeCallbacks(timeout)
        main.removeCallbacks(meter)
        Diagnostics.record(this, Event.STOP)
        cues.finished(continuous)
        val encoded = runCatching { device.stop() }.getOrNull()
        recorder = null
        if (encoded == null) {
            abort()
            Diagnostics.record(this, Event.AUDIO_ERROR)
            render()
            message("녹음이 너무 짧거나 중단되었습니다")
            return
        }
        val stream = live
        val provider = stream?.provider ?: prefs.provider
        val request = Request(provider, stream?.words ?: prefs.vocabulary(), offline, stream?.model ?: prefs.model(provider),
            continuous || prefs.data.getBoolean("auto_send", false), encoded, stream)
        if (stream != null) resumeLive = continuous
        if (busy || pending != null) {
            waiting.addLast(request)
            render()
        } else submit(request)
        if (stream != null) return
        if (continuous && pending == null && waiting.size < 3) startRecording(continuous = true)
        else if (continuous) message("전송 대기 중 · 녹음을 멈췄습니다")
    }

    private fun submit(request: Request) {
        val simulateFailure = BuildConfig.DEBUG && request.local && pending == null &&
            currentInputEditorInfo?.packageName == packageName &&
            currentInputEditorInfo?.privateImeOptions == "Givoice.simulate503"
        pending = null
        busy = true
        render()
        val session = generation
        val (provider, words, local) = request
        worker.execute { exchange ->
            val result = runCatching {
                check(generation == session)
                val bytes = request.encoded.get()
                check(generation == session)
                // Offline UI tests intentionally simulate transcription even on a silent emulator.
                if (!local && request.stream == null && bytes.isEmpty()) return@runCatching null
                check(power.isInteractive && !exchange.cancelled)
                Diagnostics.record(this, Event.REQUEST)
                if (simulateFailure) throw ServiceFailure(503)
                val raw = if (request.stream != null && !request.fileRetry) request.stream.result.get(20, java.util.concurrent.TimeUnit.SECONDS)
                    else if (local) "Givoice 테스트"
                    else provider.transcribe(bytes, prefs.token(provider), words, request.model, exchange)
                words.applyTo(raw, provider).also { replaced ->
                    if (generation == session && !exchange.cancelled)
                        Diagnostics.recognition(this, raw, replaced)
                }
            }
            if (generation != session || exchange.cancelled) return@execute
            main.post {
                val current = generation == session && power.isInteractive && isInputViewShown &&
                    !password(currentInputEditorInfo?.inputType ?: 0)
                val error = result.exceptionOrNull()
                if (current && error != null && request.stream == null && retryable(error)) pending = request
                if (current && error != null && request.stream != null &&
                    (!request.fileRetry || retryable(error)) &&
                    runCatching { request.encoded.get().isNotEmpty() }.getOrDefault(false)) {
                    pending = request.copy(model = ModelChoice(provider.preferred), fileRetry = true, autoSend = false)
                }
                if (generation != session) return@post
                busy = false
                render()
                if (!current) {
                    abort()
                    return@post
                }
                val text = result.getOrNull()
                when {
                    error != null -> Diagnostics.record(this, Diagnostics.failure(error))
                    text == null -> Diagnostics.record(this, Event.QUIET)
                    text.isBlank() -> Diagnostics.record(this, Event.EMPTY)
                }
                val input = currentInputConnection
                val editsAtCommit = editCount
                var sendResult = request.autoSend && request.stream?.draft?.edited != true
                val chat = if (sendResult && !text.isNullOrBlank()) chatPackage() else null
                val field = chat?.let { runCatching { ChatSend.focused(it) }.getOrNull() }
                val inserted = if (request.stream != null) {
                    val ok = !text.isNullOrBlank() && runCatching { writeLive(request.stream, text, true) }.getOrDefault(false)
                    if (request.stream.draft.review) sendResult = false
                    if (pending == null) {
                        live = null
                        liveInput = null
                    }
                    request.stream.cancel()
                    ok
                } else if (!text.isNullOrBlank()) input?.commitText(spacedText(input.getTextBeforeCursor(1, 0), text), 1) == true
                    else false
                if (!text.isNullOrBlank()) Diagnostics.record(this, if (inserted) Event.INPUT else Event.INPUT_FAILED)
                when {
                    pending?.fileRetry == true -> message("↻ 일반 전사를 누르면 녹음 전체를 같은 서비스의 일반 모델로 다시 보냅니다")
                    pending != null -> message(if (recorder == null) "전송 실패 · 다시 전송하거나 ×로 삭제하세요"
                        else "이전 전송 실패 · 현재 녹음을 마친 뒤 다시 전송하세요")
                    error is ServiceFailure -> message("서비스 오류 ${error.status} · 키와 단어 설정을 확인하세요")
                    error != null -> message("인식 실패 · 녹음 상태와 네트워크를 확인하세요")
                    text == null -> if (recorder == null) message("말소리가 없어 전송하지 않았습니다")
                    text.isBlank() -> message("인식된 말이 없습니다")
                    request.stream != null && (!inserted || request.stream.draft.review) -> {
                        heldResult = text
                        render()
                        message("자동 전송 보류 · 결과 복사로 전체 문장을 확인하세요")
                    }
                    !inserted || input == null -> {
                        message("입력하지 못했습니다")
                    }
                    sendResult && field == null && generation == session && currentInputConnection === input -> {
                        // Some editors accept SEND immediately but enable their send action
                        // only after the next layout. Never dispatch twice.
                        busy = true
                        render()
                        val pkg = currentInputEditorInfo.packageName
                        val id = currentInputEditorInfo.fieldId
                        val send = supportsSend()
                        main.postDelayed({
                            if (generation != session) return@postDelayed
                            if (!power.isInteractive) return@postDelayed abort()
                            val ready = editCount == editsAtCommit && isInputViewShown && currentInputConnection === input &&
                                currentInputEditorInfo?.packageName == pkg && currentInputEditorInfo?.fieldId == id &&
                                supportsSend() == send && !password(currentInputEditorInfo.inputType) &&
                                (!send || (input.getTextBeforeCursor(text.length + 1, 0)?.toString() == text &&
                                    input.getTextAfterCursor(1, 0)?.isEmpty() == true &&
                                    input.getSelectedText(0).isNullOrEmpty())) &&
                                generation == session && currentInputConnection === input && power.isInteractive
                            if (ready) pressEnter(automatic = true)
                            else {
                                Diagnostics.record(this, Event.HOLD)
                                message("전송 보류 · 입력 내용을 확인하고 직접 보내세요")
                            }
                            if (generation != session) return@postDelayed
                            busy = false
                            render()
                            resumeAfterLive(ready)
                            if (waiting.isNotEmpty()) submit(waiting.removeFirst())
                        }, autoSendDelayMs(standardSend = send))
                        return@post
                    }
                    chat != null && field != null -> {
                        // Let the app replace its microphone with a send button after commitText.
                        busy = true
                        render()
                        fun attempt(last: Boolean) {
                            if (generation == session) {
                                if (!power.isInteractive) return abort()
                                val outcome = if (editCount == editsAtCommit && currentInputConnection === input &&
                                    isInputViewShown && chatPackage() == chat) runCatching {
                                        ChatSend.click(chat, field, text)
                                    }.getOrDefault(ChatSend.Result.HOLD) else ChatSend.Result.HOLD
                                trackSend(outcome)
                                when (outcome) {
                                    ChatSend.Result.NO_BUTTON -> if (!last) {
                                        main.postDelayed({ attempt(true) }, 220L)
                                        return
                                    } else pressEnter(automatic = true)
                                    ChatSend.Result.HOLD -> message("자동 전송 보류 · 입력 내용을 확인하고 직접 보내세요")
                                    ChatSend.Result.REQUESTED -> Unit
                                }
                                busy = false
                                render()
                                resumeAfterLive(outcome != ChatSend.Result.HOLD)
                                if (waiting.isNotEmpty()) submit(waiting.removeFirst())
                            }
                        }
                        main.postDelayed({ attempt(false) }, autoSendDelayMs(standardSend = false))
                        return@post
                    }
                }
                if (request.stream != null) resumeLive = false
                if (session == generation && pending == null && waiting.isNotEmpty()) {
                    submit(waiting.removeFirst())
                }
            }
        }
    }

    private fun resumeAfterLive(sent: Boolean) {
        if (!resumeLive) return
        resumeLive = false
        if (sent) startRecording(continuous = true)
    }

    private fun abort() {
        if (recorder != null || busy || pending != null) {
            Diagnostics.record(this, if (power.isInteractive) Event.CANCEL else Event.SCREEN_OFF)
        }
        cancelReturn()
        if (::backspace.isInitialized) backspace.stopRepeating()
        generation++
        main.removeCallbacksAndMessages(null)
        finishing = false
        live?.cancel()
        live = null
        liveInput = null
        resumeLive = false
        worker.cancel()
        waiting.clear()
        heldResult = null
        pending = null
        runCatching { recorder?.stop(cancel = true) }
        if (recorder != null && power.isInteractive) cues.finished(false)
        recorder = null
        busy = false
        render()
    }

    override fun onFinishInputView(finishingInput: Boolean) {
        abort()
        super.onFinishInputView(finishingInput)
    }

    override fun onFinishInput() {
        abort()
        super.onFinishInput()
    }

    override fun onDestroy() {
        abort()
        unregisterReceiver(screen)
        worker.close()
        cues.release()
        super.onDestroy()
    }
}
