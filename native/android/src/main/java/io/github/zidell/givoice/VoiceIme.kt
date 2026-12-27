package io.github.zidell.givoice

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.inputmethodservice.InputMethodService
import android.media.MediaRecorder
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.MotionEvent
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.Toast
import java.io.File
import java.util.concurrent.Executors

internal fun password(type: Int): Boolean {
    val variant = type and InputType.TYPE_MASK_VARIATION
    return when (type and InputType.TYPE_MASK_CLASS) {
        InputType.TYPE_CLASS_NUMBER -> variant == InputType.TYPE_NUMBER_VARIATION_PASSWORD
        InputType.TYPE_CLASS_TEXT -> variant in listOf(InputType.TYPE_TEXT_VARIATION_PASSWORD,
            InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD, InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD)
        else -> false
    }
}

class VoiceIme : InputMethodService() {
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val prefs by lazy { Preferences(this) }
    private val imm by lazy { requireNotNull(getSystemService(InputMethodManager::class.java)) }
    private lateinit var mic: Button
    private lateinit var cancel: Button
    private var recorder: MediaRecorder? = null
    private var file: File? = null
    private var busy = false
    private var offline = false
    @Volatile private var generation = 0
    private var pressedAt: Long? = null
    private val timeout = Runnable { finishRecording() }

    override fun onEvaluateFullscreenMode() = false

    override fun onCreateInputView(): View {
        val bar = LinearLayout(this).apply {
            setBackgroundColor(Color.rgb(26, 32, 43))
            setPadding(8, 4, 8, 4)
            setOnApplyWindowInsetsListener { view, insets ->
                val nav = insets.getInsets(android.view.WindowInsets.Type.navigationBars())
                view.setPadding(8 + nav.left, 4, 8 + nav.right, 4 + nav.bottom)
                insets
            }
        }
        fun key(title: String, description: String, weight: Float = 1f, action: () -> Unit): Button {
            val button = Button(this).apply {
                text = title
                contentDescription = description
                textSize = 18f
                setTextColor(Color.WHITE)
                setPadding(0, 0, 0, 0)
                setBackgroundColor(Color.TRANSPARENT)
                setOnClickListener { action() }
            }
            bar.addView(button, LinearLayout.LayoutParams(0, (52 * resources.displayMetrics.density).toInt(), weight))
            return button
        }
        key("⌨", "일반 키보드") { switchKeyboard() }.setOnLongClickListener {
            imm.showInputMethodPicker()
            true
        }
        cancel = key("⚙", "설정") {
            if (recorder != null || busy) abort()
            else startActivity(Intent(this, SettingsActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        }
        mic = key("녹음", "녹음", 3f) {
            if (recorder != null) finishRecording() else startRecording()
        }
        mic.setOnTouchListener { view, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    if (recorder != null) view.performClick()
                    else if (!busy) {
                        view.performClick()
                        if (recorder != null) pressedAt = event.eventTime
                    }
                }
                MotionEvent.ACTION_UP -> {
                    pressedAt?.let { if (event.eventTime - it >= 1000) view.performClick() }
                    pressedAt = null
                }
                MotionEvent.ACTION_CANCEL -> if (pressedAt != null) abort()
            }
            true
        }
        key("⌫", "지우기") {
            val input = currentInputConnection ?: return@key
            if (input.getSelectedText(0).isNullOrEmpty()) input.deleteSurroundingTextInCodePoints(1, 0)
            else input.commitText("", 1)
        }
        key("↵", "입력") {
            if (!sendDefaultEditorAction(true)) sendKeyChar('\n')
        }
        render()
        return bar
    }

    private fun render() {
        if (!::mic.isInitialized) return
        val running = recorder != null
        mic.text = when {
            password(currentInputEditorInfo?.inputType ?: 0) -> "녹음 잠김"
            running -> "■  완료"
            busy -> "인식 중…"
            else -> "●  녹음"
        }
        mic.contentDescription = mic.text
        mic.setBackgroundColor(if (running) Color.rgb(186, 48, 63) else Color.rgb(20, 104, 98))
        cancel.text = if (running || busy) "×" else "⚙"
        cancel.contentDescription = when {
            running -> "녹음 취소"
            busy -> "결과 무시"
            else -> "설정"
        }
    }

    override fun onStartInput(attribute: EditorInfo, restarting: Boolean) {
        super.onStartInput(attribute, restarting)
        abort()
    }

    override fun onStartInputView(info: EditorInfo, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        ReturnService.reset()
        render()
        if (password(info.inputType)) switchKeyboard()
    }

    private fun switchKeyboard() {
        abort()
        val choices = typingKeyboards()
        val previous = prefs.data.getString("keyboard", null)
        val target = choices.firstOrNull { it.id == previous } ?: choices.firstOrNull()
        if (target == null) {
            imm.showInputMethodPicker()
            return
        }
        switchInputMethod(target.id)
        ReturnService.followSwitch(target.id)
    }

    private fun message(text: String) = Toast.makeText(this, text, Toast.LENGTH_SHORT).show()

    @Suppress("DEPRECATION")
    private fun startRecording() {
        if (busy || recorder != null || password(currentInputEditorInfo?.inputType ?: 0)) return
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            message("Givoice 설정에서 마이크를 허용하세요")
            return
        }
        offline = BuildConfig.DEBUG && prefs.data.getBoolean("offline", false)
        if (!offline && !prefs.data.contains(prefs.provider.name)) {
            message("Givoice 설정에서 API 키를 저장하세요")
            return
        }
        try {
            val audio = File.createTempFile("voice-", ".m4a", cacheDir)
            file = audio
            val device = MediaRecorder()
            recorder = device
            device.setAudioSource(MediaRecorder.AudioSource.MIC)
            device.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4)
            device.setAudioEncoder(MediaRecorder.AudioEncoder.AAC)
            device.setAudioSamplingRate(44100)
            device.setAudioEncodingBitRate(96000)
            device.setOutputFile(audio)
            device.prepare()
            device.start()
            main.postDelayed(timeout, 120000)
            render()
        } catch (_: Exception) {
            abort()
            message("녹음을 시작하지 못했습니다")
        }
    }

    private fun finishRecording() {
        val device = recorder ?: return
        val audio = file ?: return
        main.removeCallbacks(timeout)
        pressedAt = null
        val ok = runCatching { device.stop() }.isSuccess
        device.release()
        recorder = null
        file = null
        if (!ok) {
            audio.delete()
            render()
            message("녹음이 너무 짧거나 중단되었습니다")
            return
        }
        busy = true
        render()
        val session = generation
        val provider = prefs.provider
        val local = offline
        worker.execute {
            val result = try {
                if (generation != session) return@execute
                runCatching {
                    if (local) "Givoice 테스트" else provider.transcribe(audio, prefs.token(provider))
                }
            } finally {
                audio.delete()
            }
            main.post {
                if (generation != session) return@post
                busy = false
                render()
                if (!isInputViewShown || password(currentInputEditorInfo?.inputType ?: 0)) return@post
                val text = result.getOrNull()
                when {
                    text == null -> message("인식 실패 · 네트워크와 API 키를 확인하세요")
                    text.isBlank() -> message("인식된 말이 없습니다")
                    currentInputConnection?.commitText(text, 1) != true -> message("입력하지 못했습니다")
                }
            }
        }
    }

    private fun abort() {
        generation++
        main.removeCallbacks(timeout)
        pressedAt = null
        recorder?.release()
        recorder = null
        file?.delete()
        file = null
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
        worker.shutdown()
        super.onDestroy()
    }
}
