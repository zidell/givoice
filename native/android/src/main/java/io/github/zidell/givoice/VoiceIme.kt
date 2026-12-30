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
    private lateinit var preview: LiveBubble
    private var previewOwner: LiveDraft? = null
    private lateinit var bar: VoiceBar
    private lateinit var controls: Map<BarKey, Button>
    private lateinit var cancel: Button
    private lateinit var enter: Button
    private lateinit var backspace: BackspaceButton
    private val keyLog = EventThrottle()
    private var recorder: AudioCapture? = null
    // The request being transcribed, so that cancel can undo and stop it.
    private var sending: LiveDraft? = null
    private var live: LiveSession? = null
    // Realtime text of the recording in progress.
    private var draft: LiveDraft? = null
    private var finishing = false
    private var editCount = 0
    private var busy = false
    private var offline = false
    private data class Request(
        val provider: Provider, val words: Vocabulary, val local: Boolean,
        val model: ModelChoice, val autoSend: Boolean, val encoded: Future<ByteArray>,
        val live: LiveSession? = null, val draft: LiveDraft? = null
    )
    private val waiting = ArrayDeque<Request>()
    private var pending: Request? = null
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
            val levels = active.spectrum()
            mic.sample(levels)
            if (previewOwner != null) preview.sample(mic.elapsedLabel, levels.maxOrNull()?.toFloat() ?: 0f)
            showDraft()
            main.postDelayed(this, 80)
        }
    }

    override fun onEvaluateFullscreenMode() = false

    // Only the capsule changes width. Keep the recording controls anchored below it.
    private fun showBubble(owner: LiveDraft?) {
        if (!::preview.isInitialized || owner === previewOwner) return
        previewOwner = owner
        preview.reset()
        preview.visibility = if (owner != null) View.VISIBLE else View.GONE
    }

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
            if (recorder != null || busy || pending != null) {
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
                retry != null -> submit(retry)
                else -> startRecording()
            }
        }
        mic.begin = { mic.performClick(); recorder != null }
        mic.cancelRecording = ::abort
        backspace = BackspaceButton(this).apply { showKey(BarKey.DELETE) }
        key(backspace) {
            userEdit()
            logKey(deleteOne())
        }
        val space = key {
            userEdit()
            currentInputConnection?.commitText(" ", 1)
        }.apply { showKey(BarKey.SPACE) }
        enter = key {
            if (recorder != null) {
                finishRecording(continuous = true)
            } else if (busy) {
                logKey(Event.ENTER_BUSY)
                message("처리 중이라 엔터를 보내지 않았습니다")
            } else pressEnter(automatic = false)
        }
        controls = mapOf(BarKey.KEYBOARD to keyboard, BarKey.DELETE to backspace,
            BarKey.SETTINGS to cancel, BarKey.ENTER to enter, BarKey.CANCEL to cancel, BarKey.SEND to enter,
            BarKey.SPACE to space)
        previewOwner = null
        preview = LiveBubble(this).apply { visibility = View.GONE }
        render()
        return android.widget.LinearLayout(this).apply {
            orientation = android.widget.LinearLayout.VERTICAL
            addView(preview, -1, -2)
            addView(bar, -1, -2)
        }
    }

    private fun liveSession(): LiveSession? {
        val provider = prefs.provider
        val model = prefs.model(provider)
        if (offline || model.id !in provider.liveModels()) return null
        var session: LiveSession? = null
        val words = prefs.vocabulary()
        session = LiveSession(provider, model, words) { heard, confirmed ->
            main.post {
                val current = draft
                if (current != null && current.session === session && recorder != null) {
                    current.confirmed = words.applyTo(confirmed, provider, final = false)
                    current.latest = words.applyTo(livePreview(heard), provider, final = false)
                    showDraft()
                }
            }
        }
        // A failed connection falls back to sending the recording.
        return runCatching { session.apply { start(prefs.token(provider)) } }.getOrNull()
    }

    /**
     * Apps replace the connection or clear the field when the user sends.
     * Whatever disappeared stays sent, and later words continue from there.
     */
    private fun follow(draft: LiveDraft) {
        val input = currentInputConnection ?: return
        val kept = draft.shown.isEmpty() ||
            input.getTextBeforeCursor(draft.shown.length, 0)?.toString() == draft.shown
        if (input !== draft.input) {
            draft.input = input
            if (!kept) draft.sent()
        }
    }

    override fun onUpdateSelection(oldSelStart: Int, oldSelEnd: Int, newSelStart: Int, newSelEnd: Int,
                                   candidatesStart: Int, candidatesEnd: Int) {
        super.onUpdateSelection(oldSelStart, oldSelEnd, newSelStart, newSelEnd, candidatesStart, candidatesEnd)
        val current = listOfNotNull(draft, sending).firstOrNull { it.shown.isNotEmpty() || it.attached } ?: return
        if (candidatesStart >= 0) {
            current.attached = true
        } else if (current.attached && current.shown.isNotEmpty() && current.input === currentInputConnection &&
            current.input.getTextBeforeCursor(current.shown.length, 0)?.toString() != current.shown) {
            current.sent()
        }
    }

    // An earlier result still on its way would replace this one's text, so wait for it.
    private fun showDraft() {
        val current = draft ?: return
        if (busy || pending != null) return
        if (!current.bubble && current.latest.isNotEmpty()) {
            follow(current)
            if (current.awaitingCheck) return
            val first = !current.wrote
            current.show(current.latest)
            if (first && current.awaitingCheck) {
                val expected = current.shown
                main.postDelayed({
                    if (draft === current && current.input === currentInputConnection) {
                        current.verify(expected)
                        showDraft()
                    }
                }, 180)
            }
        }
        if (current.bubble) {
            showBubble(current)
            val text = current.remaining(current.latest)
            val stable = current.remaining(current.confirmed)
            if (previewOwner === current)
                preview.caption(text, if (text.startsWith(stable)) stable.length else 0)
        }
    }

    private fun userEdit() {
        editCount++
        listOfNotNull(sending, draft).firstOrNull { it.shown.isNotEmpty() }?.userEdit()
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

    private fun render() {
        if (!::mic.isInitialized) return
        val running = recorder != null
        val owner = if (running) draft else sending
        showBubble(owner?.takeIf { it.bubble })
        if (!running && previewOwner != null) preview.finish()
        // Keep the cancel key where it was while recording until the text is final.
        val mode = if (running || busy) BarMode.RECORDING else BarMode.IDLE
        bar.arrange(mode.read(prefs), controls)
        val send = supportsSend()
        enter.showKey(if (running || busy || send) BarKey.SEND else BarKey.ENTER)
        if (send && !running) enter.contentDescription = "전송"
        enter.alpha = if (busy && !running) 0.35f else 1f
        if (!running) mic.reset()
        mic.text = when {
            password(currentInputEditorInfo?.inputType ?: 0) -> "녹음 잠김"
            running -> mic.elapsedLabel
            busy -> "인식 중…"
            pending != null -> "↻ 다시 전송"
            else -> "●  녹음"
        }
        mic.contentDescription = if (running) "녹음 완료" else mic.text
        mic.style(running, pending != null, busy)
        val cancelling = running || busy || pending != null
        cancel.showKey(if (cancelling) BarKey.CANCEL else BarKey.SETTINGS)
        cancel.contentDescription = when {
            running -> "녹음 취소"
            busy -> "전송 취소"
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
            val live = liveSession()
            val input = currentInputConnection
            draft = if (live != null && input != null && pending == null) LiveDraft(input, live,
                prefs.data.getString("live_input", "auto") ?: "auto",
                currentInputEditorInfo?.inputType == InputType.TYPE_NULL) else null
            recorder = AudioCapture(live).apply { start() }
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
        val encoded = runCatching { device.stop() }.getOrNull()
        cues.finished(continuous)
        recorder = null
        val written = draft
        draft = null
        if (encoded == null) {
            device.live?.cancel()
            written?.erase()
            Diagnostics.record(this, Event.AUDIO_ERROR)
            render()
            message("녹음이 너무 짧거나 중단되었습니다")
            return
        }
        val provider = prefs.provider
        val request = Request(provider, prefs.vocabulary(), offline, prefs.model(provider),
            continuous || prefs.data.getBoolean("auto_send", false), encoded, device.live, written)
        if (busy || pending != null) {
            waiting.addLast(request)
            render()
        } else submit(request)
        if (continuous && pending == null && waiting.size < 3) startRecording(continuous = true)
        else if (continuous) message("전송 대기 중 · 녹음을 멈췄습니다")
    }

    private fun submit(request: Request) {
        val simulateFailure = BuildConfig.DEBUG && request.local && pending == null &&
            currentInputEditorInfo?.packageName == packageName &&
            currentInputEditorInfo?.privateImeOptions == "Givoice.simulate503"
        pending = null
        busy = true
        sending = request.draft
        live = request.live
        render()
        val session = generation
        val (provider, words, local) = request
        worker.execute { exchange ->
            val result = runCatching {
                check(generation == session)
                val bytes = request.encoded.get()
                check(generation == session)
                // Offline UI tests intentionally simulate transcription even on a silent emulator.
                if (!local && bytes.isEmpty()) {
                    request.live?.cancel()
                    return@runCatching null
                }
                check(power.isInteractive && !exchange.cancelled)
                Diagnostics.record(this, Event.REQUEST)
                if (simulateFailure) throw ServiceFailure(503)
                val streamed = request.live?.await({ generation != session || exchange.cancelled })
                val model = if (request.model.id in provider.liveModels()) provider.fallbackModel()
                    else request.model
                val raw = if (local) "Givoice 테스트"
                    else streamed ?: provider.transcribe(bytes, prefs.token(provider), words, model, exchange)
                val replaced = words.applyTo(raw, provider)
                if (generation == session && !exchange.cancelled)
                    Diagnostics.recognition(this, raw, replaced)
                replaced
            }
            if (generation != session || exchange.cancelled) return@execute
            main.post {
                val current = generation == session && power.isInteractive && isInputViewShown &&
                    !password(currentInputEditorInfo?.inputType ?: 0)
                val error = result.exceptionOrNull()
                if (current && error != null && retryable(error)) pending = request.copy(live = null, draft = null)
                if (generation != session) return@post
                sending = null
                live = null
                busy = false
                render()
                if (!current) {
                    abort()
                    return@post
                }
                request.draft?.takeIf { it.wrote }?.let(::follow)
                // Words the user already sent from the app must not be written again.
                val whole = result.getOrNull()
                val text = whole?.let { request.draft?.remaining(it) ?: it }
                // Text the user corrected is still theirs to send.
                val edited = request.draft?.edited == true
                if (!whole.isNullOrBlank() && text.isNullOrBlank() && !edited) {
                    Diagnostics.record(this, Event.INPUT)
                    if (waiting.isNotEmpty()) submit(waiting.removeFirst())
                    return@post
                }
                when {
                    error != null -> Diagnostics.record(this, Diagnostics.failure(error))
                    text == null -> Diagnostics.record(this, Event.QUIET)
                    text.isBlank() -> Diagnostics.record(this, Event.EMPTY)
                }
                val input = currentInputConnection
                val written = request.draft?.takeIf { it.wrote && it.input === input }
                if (error != null || text.isNullOrBlank()) written?.erase()
                val editsAtCommit = editCount
                val chat = if (request.autoSend && (edited || !text.isNullOrBlank())) chatPackage() else null
                val field = chat?.let { runCatching { ChatSend.focused(it) }.getOrNull() }
                when {
                    pending != null -> message(if (recorder == null) "전송 실패 · 다시 전송하거나 ×로 삭제하세요"
                        else "이전 전송 실패 · 현재 녹음을 마친 뒤 다시 전송하세요")
                    error is ServiceFailure -> message("서비스 오류 ${error.status} · 키와 단어 설정을 확인하세요")
                    error != null -> message("인식 실패 · 녹음 상태와 네트워크를 확인하세요")
                    text == null -> if (recorder == null) message("말소리가 없어 전송하지 않았습니다")
                    text.isBlank() && !edited -> message("인식된 말이 없습니다")
                    (written?.commit(whole!!) ?:
                        input?.commitText(spacedText(input.getTextBeforeCursor(1, 0), text), 1))?.also {
                        Diagnostics.record(this, if (it) Event.INPUT else Event.INPUT_FAILED)
                    } != true -> {
                        if (input == null) Diagnostics.record(this, Event.INPUT_FAILED)
                        message("입력하지 못했습니다")
                    }
                    request.autoSend && field == null && generation == session && currentInputConnection === input -> {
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
                                (!send || edited || (input.getTextBeforeCursor(text.length + 1, 0)?.toString() == text &&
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
                                        ChatSend.click(chat, field, text.takeUnless { edited })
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
                                if (waiting.isNotEmpty()) submit(waiting.removeFirst())
                            }
                        }
                        main.postDelayed({ attempt(false) }, autoSendDelayMs(standardSend = false))
                        return@post
                    }
                }
                if (session == generation && pending == null && waiting.isNotEmpty()) {
                    submit(waiting.removeFirst())
                }
            }
        }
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
        worker.cancel()
        // Cancelling removes the text still being composed in the same field.
        for (typed in listOfNotNull(draft) + waiting.mapNotNull { it.draft } + listOfNotNull(sending)) {
            if (typed.input === currentInputConnection) typed.erase()
        }
        draft?.session?.cancel()
        draft = null
        sending = null
        waiting.forEach { it.live?.cancel() }
        waiting.clear()
        pending = null
        runCatching { recorder?.stop(cancel = true) }
        if (recorder != null && power.isInteractive) cues.finished(false)
        recorder = null
        live?.cancel()
        live = null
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
