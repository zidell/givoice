package io.github.zidell.givoice

import android.app.Activity
import android.content.Context
import android.os.Bundle
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.text.InputType
import android.util.Base64
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.*
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal enum class ReturnPosition(val label: String) {
    LEFT("왼쪽 위"), CENTER("가운데"), RIGHT("오른쪽 위");

    companion object {
        fun read(saved: String?, legacyLeft: Boolean?): ReturnPosition =
            entries.firstOrNull { it.name == saved } ?: when (legacyLeft) {
                true -> LEFT
                false -> RIGHT
                null -> CENTER
            }
    }
}

class Preferences(context: Context) {
    companion object {
        val recordingLimits = listOf(10, 20, 30, 60)
        private const val LIMIT_KEY = "recording_time_limit_minutes"
    }
    val data = context.getSharedPreferences("voice", Context.MODE_PRIVATE)
    internal var returnPosition: ReturnPosition
        get() = ReturnPosition.read(
            data.getString("return_position", null),
            if (data.contains("return_on_left")) data.getBoolean("return_on_left", false) else null
        )
        set(value) { data.edit().putString("return_position", value.name).remove("return_on_left").apply() }
    var recordingMinutes: Int
        get() = data.getInt(LIMIT_KEY, 30).takeIf { it in recordingLimits } ?: 30
        set(value) {
            require(value in recordingLimits)
            data.edit().putInt(LIMIT_KEY, value).apply()
        }
    val liveInput get() = data.getString("live_input", null)
        ?.takeIf { it == "auto" || it == "bubble" } ?: "direct"
    val provider get() = Provider.valueOf(data.getString("provider", Provider.Groq.name)!!)
    internal fun vocabulary() = Vocabulary(data.getString("terms", "").orEmpty(), data.getString("rules", "").orEmpty(),
        data.getInt("command_similarity", 100))
    private fun key(): SecretKey = storageKey("givoice")

    internal fun storageKey(alias: String): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }

        return store.getKey(alias, null) as? SecretKey ?: KeyGenerator.getInstance("AES", "AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes("GCM").setEncryptionPaddings("NoPadding").build())
            generateKey()
        }
    }

    internal fun model(provider: Provider) = ModelChoice(
        data.getString("model.${provider.name}", null) ?: provider.preferred,
        data.getBoolean("no_verbatim", true)
    )

    internal fun save(provider: Provider, value: String, model: ModelChoice) {
        val edit = data.edit().putString("provider", provider.name)
            .putString("model.${provider.name}", model.id)
        if (provider == Provider.ElevenLabs) edit.putBoolean("no_verbatim", model.noVerbatim)
        if (value.isNotEmpty()) {
            require(provider.matches(value))
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.ENCRYPT_MODE, key())
            val bytes = cipher.iv + cipher.doFinal(value.toByteArray())
            edit.putString(provider.name, Base64.encodeToString(bytes, Base64.NO_WRAP))
        }
        edit.apply()
    }

    fun token(provider: Provider): String {
        val bytes = Base64.decode(requireNotNull(data.getString(provider.name, null)), Base64.NO_WRAP)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, bytes, 0, 12))
        return String(cipher.doFinal(bytes, 12, bytes.size - 12), Charsets.UTF_8)
    }
}

internal fun Context.typingKeyboards() =
    requireNotNull(getSystemService(InputMethodManager::class.java)).enabledInputMethodList.filter { ime ->
        ime.packageName != packageName && (ime.subtypeCount == 0 ||
            (0 until ime.subtypeCount).any { ime.getSubtypeAt(it).mode == "keyboard" })
    }

class SettingsActivity : Activity() {
    private lateinit var catalog: ModelPicker
    private lateinit var guide: SetupGuide
    private var updateTyping: (() -> Unit)? = null
    private var previewCues: RecordingCues? = null
    private var lastPreview = 0L

    private fun previewVolume() {
        val cues = previewCues ?: RecordingCues(this).also { previewCues = it }
        lastPreview = android.os.SystemClock.uptimeMillis()
        cues.started()
    }

    private var up = false
    private var unregisterBack: (() -> Unit)? = null

    fun showTitle(value: String, showUp: Boolean) {
        actionBar?.title = value
        if (up == showUp) return
        up = showUp
        actionBar?.setDisplayHomeAsUpEnabled(up)
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            unregisterBack?.invoke()
            unregisterBack = null
            if (up) {
                val callback = android.window.OnBackInvokedCallback { guide.back() }
                onBackInvokedDispatcher.registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback)
                unregisterBack = { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(callback) }
            }
        }
    }

    override fun onNavigateUp() = guide.back()

    @Suppress("DEPRECATION", "OVERRIDE_DEPRECATION")
    override fun onBackPressed() {
        if (!guide.back()) super.onBackPressed()
    }

    override fun onStart() {
        super.onStart()
        guide.start()
    }

    override fun onStop() {
        previewCues?.release()
        previewCues = null
        lastPreview = 0L
        guide.clearReportConsent()
        guide.stop()
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        guide.refresh()
        updateTyping?.invoke()
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        if (code == 1 && results.isNotEmpty())
            guide.permissionResult(results[0] == android.content.pm.PackageManager.PERMISSION_GRANTED)
    }

    override fun onDestroy() {
        unregisterBack?.invoke()
        if (::catalog.isInitialized) catalog.close()
        super.onDestroy()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putInt("settings_page", guide.page)
        outState.putString("draft_provider", catalog.provider.name)
        super.onSaveInstanceState(outState)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Diagnostics.record(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val prefs = Preferences(this)
        val density = resources.displayMetrics.density
        fun dp(value: Int) = (value * density).toInt()
        val accent = android.graphics.Color.rgb(20, 152, 132)
        var column = LinearLayout(this).apply {
            isFocusableInTouchMode = true
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), dp(24))
        }
        val toolbar = Toolbar(this)
        val menu = ListView(this)
        val scroll = ScrollView(this).apply { addView(column) }
        val content = ViewAnimator(this).apply {
            animateFirstView = false
            scroll.setBackgroundColor(android.graphics.Color.WHITE)
            menu.setBackgroundColor(android.graphics.Color.WHITE)
            addView(menu)
            addView(scroll)
        }
        setContentView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(android.graphics.Color.WHITE)
            addView(toolbar)
            addView(content, LinearLayout.LayoutParams(-1, 0, 1f))
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(android.view.WindowInsets.Type.systemBars() or
                    android.view.WindowInsets.Type.ime() or android.view.WindowInsets.Type.displayCutout())
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
                insets
            }
        })
        setActionBar(toolbar)
        window.insetsController?.setSystemBarsAppearance(
            android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS,
            android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS)
        fun itemLayout(gap: Int) = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(gap) }
        fun heading(title: String) = TextView(this).apply {
            text = title
            textSize = 18f
            setTextColor(accent)
            typeface = android.graphics.Typeface.create(typeface, 700, false)
            isAccessibilityHeading = true
            column.addView(this, itemLayout(if (column.childCount == 0) 0 else 28))
        }
        fun label(title: String, gap: Int = 6) = column.addView(TextView(this).apply {
            text = title
            textSize = 15f
            setTextColor(muted)
            setPadding(0, dp(gap), 0, dp(6))
        })
        fun button(title: String, action: () -> Unit) = Button(this).apply {
            text = title
            isAllCaps = false
            setTextColor(ink)
            gravity = android.view.Gravity.START or android.view.Gravity.CENTER_VERTICAL
            setPadding(dp(12), 0, dp(12), 0)
            backgroundTintList = android.content.res.ColorStateList.valueOf(android.graphics.Color.rgb(234, 240, 242))
            setOnClickListener { action() }
            column.addView(this, itemLayout(10))
        }
        guide = SetupGuide(this, prefs, scroll, column, menu)
        column = guide.service.body
        label("선택한 서비스에 음성을 보냅니다. 요금이 발생할 수 있어요.")
        val initial = savedInstanceState?.getString("draft_provider")?.let { Provider.valueOf(it) } ?: prefs.provider
        val providers = RadioGroup(this)
        for (provider in Provider.entries) {
            providers.addView(RadioButton(this).apply {
                id = android.view.View.generateViewId()
                text = if (provider == Provider.Groq) "Groq  ·  추천  ·  무료 플랜 (사용량 제한)" else provider.name
                minHeight = dp(48)
                tag = provider
                isChecked = provider == initial
            }, RadioGroup.LayoutParams(RadioGroup.LayoutParams.MATCH_PARENT, RadioGroup.LayoutParams.WRAP_CONTENT))
        }
        column.addView(providers)
        val instructions = TextView(this).apply {
            textSize = 15f
            setLineSpacing(dp(3).toFloat(), 1f)
            accessibilityLiveRegion = android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        column.addView(instructions, itemLayout(20))
        val issue = TextView(this).apply {
            textSize = 16f
            setTextColor(android.graphics.Color.rgb(22, 85, 174))
            paintFlags = paintFlags or android.graphics.Paint.UNDERLINE_TEXT_FLAG
            minHeight = dp(48)
            gravity = android.view.Gravity.CENTER_VERTICAL
            isFocusable = true
        }
        column.addView(issue)
        val secret = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            isSaveEnabled = false
            importantForAutofill = android.view.View.IMPORTANT_FOR_AUTOFILL_NO
        }
        column.addView(secret)
        heading("음성 인식 모델")
        catalog = ModelPicker(this, prefs, initial, secret, column) { guide.saved(secret) }
        fun showProvider(provider: Provider) {
            instructions.text = if (provider == Provider.Groq)
                "1. 아래 링크에서 Groq에 가입하거나 로그인하세요.\n" +
                "2. 프로젝트를 묻는다면 기본 프로젝트를 선택하세요.\n" +
                "3. ‘Create API Key’를 누르고 이름에 Givoice를 적어 키를 만드세요.\n" +
                "4. gsk_로 시작하는 키 전체를 복사한 뒤 이 앱에 붙여 넣고 저장하세요."
            else "아래 링크에서 ${provider.name}에 로그인해 API 키를 만드세요. 키 전체를 복사한 뒤 이 앱에 붙여 넣고 저장하세요."
            issue.text = getString(R.string.issue_key, provider.name)
            issue.setOnClickListener { guide.issueKey(provider) }
        }
        showProvider(initial)
        providers.setOnCheckedChangeListener { group, id ->
            val provider = group.findViewById<RadioButton>(id).tag as Provider
            catalog.select(provider)
            showProvider(provider)
        }
        button("모델 목록 새로고침  ↻") { catalog.refresh() }
        val saveService = button("서비스 설정 저장") { catalog.save() }
        saveService.gravity = android.view.Gravity.CENTER
        val liveInput = Spinner(this)
        catalog.onStateChange = {
            liveInput.isEnabled = catalog.isLive
            liveInput.alpha = if (catalog.isLive) 1f else 0.5f
            val stored = prefs.provider
            val pending = catalog.changed
            val hasSavedKey = prefs.data.contains(stored.name)
            val active = if (hasSavedKey) "${stored.name} · ${prefs.model(stored).id}" else "API 키 필요"
            when {
                pending -> guide.service.describe("저장 전 변경 있음  ·  $active", amber)
                hasSavedKey -> guide.service.describe("✓ 키 저장됨  ·  $active", teal)
                else -> guide.service.describe(active, amber)
            }
            saveService.saveState(pending && catalog.hasKey, "서비스 설정 저장",
                if (!catalog.hasKey) "API 키를 입력하세요" else "✓ 서비스 설정 저장됨")
        }
        catalog.onStateChange()
        column = guide.sound.body
        label("변경 즉시 적용됩니다.")
        fun soundSummary() {
            val state = if (prefs.data.getBoolean("auto_send", false)) "켜짐" else "꺼짐"
            val level = prefs.data.getInt("cue_volume", RecordingCues.DEFAULT_VOLUME)
            guide.sound.describe("최대 ${prefs.recordingMinutes}분  ·  자동 엔터 $state  ·  효과음 $level%")
        }
        soundSummary()
        heading("버튼 배치")
        label("버튼을 원하는 자리로 끌거나 두 자리를 차례로 누르세요. 가운데 녹음 버튼은 고정됩니다.")
        label("기본 상태")
        val idleBar = BarEditor(column, prefs, BarMode.IDLE)
        label("녹음 중", gap = 18)
        val recordingBar = BarEditor(column, prefs, BarMode.RECORDING)
        button("두 줄 모두 기본 배치로 복원") {
            idleBar.reset()
            recordingBar.reset()
        }
        heading("일반 키보드의 복귀 마이크 위치")
        column.addView(RadioGroup(this).apply {
            orientation = LinearLayout.HORIZONTAL
            val selected = prefs.returnPosition
            ReturnPosition.entries.forEach { position ->
                addView(RadioButton(context).apply {
                    id = android.view.View.generateViewId()
                    text = position.label
                    isChecked = selected == position
                    setOnClickListener {
                        prefs.returnPosition = position
                        ReturnService.refreshPosition()
                    }
                }, RadioGroup.LayoutParams(0, dp(48), 1f))
            }
        })
        heading("최대 녹음 시간")
        column.addView(Spinner(this).apply {
            contentDescription = "최대 녹음 시간"
            val limits = Preferences.recordingLimits
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item, limits.map { "${it}분" })
            setSelection(limits.indexOf(prefs.recordingMinutes))
            onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>, view: android.view.View?, position: Int, id: Long) {
                    if (limits[position] == prefs.recordingMinutes) return
                    prefs.recordingMinutes = limits[position]
                    soundSummary()
                }
                override fun onNothingSelected(parent: AdapterView<*>) = Unit
            }
        }, LinearLayout.LayoutParams.MATCH_PARENT, dp(48))
        label("시간이 되면 녹음을 마치고 음성을 인식합니다.")
        heading("실시간 입력")
        val modes = listOf("bubble", "auto", "direct")
        column.addView(liveInput.apply {
            contentDescription = "실시간 입력"
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item,
                listOf("항상 버블로 표시", "커서 입력이 안 될 때 버블로 표시", "가능할 때만 커서에 입력"))
            setSelection(modes.indexOf(prefs.liveInput))
            onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>, view: android.view.View?, position: Int, id: Long) {
                    if (parent.isEnabled && modes[position] != prefs.liveInput)
                        prefs.data.edit().putString("live_input", modes[position]).apply()
                }
                override fun onNothingSelected(parent: AdapterView<*>) = Unit
            }
        }, LinearLayout.LayoutParams.MATCH_PARENT, dp(48))
        label("OpenAI·ElevenLabs 실시간 모델에서만 설정할 수 있습니다. 기본값은 가능한 앱에서만 커서에 입력하고, 그 외에는 최종 결과만 입력합니다.")
        val volume = heading("")
        column.addView(SeekBar(this).apply {
            max = 100
            progress = prefs.data.getInt("cue_volume", RecordingCues.DEFAULT_VOLUME)
            volume.text = getString(R.string.cue_volume, progress)
            contentDescription = volume.text
            var dragging = false
            var unplayed = false
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                    volume.text = getString(R.string.cue_volume, value)
                    bar.contentDescription = volume.text
                    if (fromUser) {
                        prefs.data.edit().putInt("cue_volume", value).apply()
                        // A cue lasts 289 ms. Sample a drag at most once per cue, then play the final value.
                        unplayed = dragging && value > 0 && android.os.SystemClock.uptimeMillis() - lastPreview < 300
                        if (!unplayed) previewVolume()
                        soundSummary()
                    }
                }
                override fun onStartTrackingTouch(bar: SeekBar) {
                    dragging = true
                    unplayed = false
                }
                override fun onStopTrackingTouch(bar: SeekBar) {
                    dragging = false
                    if (unplayed) previewVolume()
                    unplayed = false
                }
            })
        }, LinearLayout.LayoutParams.MATCH_PARENT, dp(48))
        column.addView(Switch(this).apply {
            text = "인식 후 자동 엔터"
            minHeight = dp(48)
            isChecked = prefs.data.getBoolean("auto_send", false)
            setOnCheckedChangeListener { _, checked ->
                prefs.data.edit().putBoolean("auto_send", checked).apply()
                soundSummary()
            }
        }, itemLayout(24))
        label("켜면 인식한 글을 입력한 뒤 전송하거나 줄을 바꿉니다. 보내기 전에 검토하려면 꺼 두세요.")
        label("녹음 중 종이비행기를 누르면 이 설정과 관계없이 이번 문장을 전송하고 다음 녹음을 시작합니다.")
        label("×를 누르거나 화면을 끄면 녹음과 전송을 취소합니다. 이미 서버에 도착한 음성은 회수할 수 없습니다.")
        column = guide.keyboard.body
        heading("기기 설정 변경")
        button("마이크 권한 관리   ›") { guide.microphone() }
        button("키보드 목록 열기   ›") { guide.keyboards() }
        button("기본 키보드 선택   ›") { guide.choose() }
        guide.addKeyboardOptions()
        val typing = button("일반 키보드 선택   ›") {
            val choices = typingKeyboards()
            if (choices.isEmpty()) {
                Toast.makeText(this, "먼저 일반 키보드를 활성화하세요", Toast.LENGTH_SHORT).show()
            } else {
                android.app.AlertDialog.Builder(this)
                    .setItems(choices.map { it.loadLabel(packageManager) }.toTypedArray()) { _, index ->
                        prefs.data.edit().putString("keyboard", choices[index].id).apply()
                        updateTyping?.invoke()
                    }.show()
            }
        }
        updateTyping = {
            val selected = prefs.data.getString("keyboard", null)
            val name = typingKeyboards().firstOrNull { it.id == selected }?.loadLabel(packageManager) ?: "자동 선택"
            typing.text = listOf("일반 키보드", "$name   ›").joinToString("  ·  ")
        }
        column = guide.words.body
        heading("선호 단어")
        label("사람 이름이나 제품명을 한 줄에 하나씩 적으세요. 인식 서비스에 힌트로 보내며, 결과가 항상 이 표기로 바뀌지는 않습니다.")
        val terms = EditText(this).apply {
            hint = "예) Givoice"
            minLines = 2
            maxLines = 6
            gravity = android.view.Gravity.TOP
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
            setText(prefs.data.getString("terms", ""))
            column.addView(this)
        }
        val saved = prefs.data.getString("rules", "").orEmpty().lines()
            .filter { it.isNotBlank() }.map(WordRule::parse).sortedBy { it.command }
        var baseline = saved.joinToString("\n") { it.encode() }
        var updateWords: () -> Unit = {}
        fun section(command: Boolean): () -> List<WordRule> {
            val title = if (command) "명령어 치환" else "치환 단어"
            heading(title)
            label(if (command) "발화 전체와 가장 비슷한 표현을 선택합니다. 동점이면 등록 순서를 따릅니다. 왼쪽에 ‘클리어, clear’를, 오른쪽에 ‘/clear’를 등록하면 기본 설정에서 ‘Clear?’도 바뀌고 ‘클리어 해줘’에는 적용되지 않습니다. 여러 표현은 쉼표로 구분하세요. 대소문자와 문장부호는 무시합니다."
                else "문장 안에서도 왼쪽 단어를 오른쪽 표기로 바꿉니다. 예를 들어 ‘지보이스 실행’을 ‘Givoice 실행’으로 바꿀 수 있습니다. 대소문자를 구분하며, 오른쪽을 비우면 해당 단어를 지웁니다. 두 종류의 치환 모두 기기에서 처리합니다.")
            val area = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            column.addView(area)
            val rows = mutableListOf<Pair<EditText, EditText>>()
            fun add(rule: WordRule) {
                val row = LinearLayout(this)
                fun field(value: String, example: String, name: String) = EditText(this).apply {
                    setSingleLine()
                    hint = example
                    contentDescription = "$title $name"
                    textSize = 15f
                    setText(value)
                    watch { updateWords() }
                    row.addView(this, LinearLayout.LayoutParams(0, dp(50), 1f))
                }
                val left = field(rule.from, if (command) "클리어, clear" else "지보이스", "말할 표현")
                val right = field(rule.to, if (command) "/clear" else "Givoice", "입력할 내용")
                val pair = left to right
                rows.add(pair)
                row.addView(Button(this).apply {
                    text = "×"
                    contentDescription = "$title 삭제"
                    setPadding(0, 0, 0, 0)
                    setOnClickListener { rows.remove(pair); area.removeView(row); updateWords() }
                }, dp(48), dp(50))
                area.addView(row)
            }
            val blank = WordRule("", "", command)
            saved.filter { it.command == command }.ifEmpty { listOf(blank) }.forEach(::add)
            button("+ $title 추가") { add(blank) }
            return {
                rows.map { (left, right) -> WordRule(left.text.toString().trim(), right.text.toString().trim(), command) }
                    .filter { it.from.isNotEmpty() || it.to.isNotEmpty() }
            }
        }
        val words = section(false)
        heading("명령어 유사도 (%)")
        val similarity = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_NUMBER
            setText(prefs.data.getInt("command_similarity", 100).toString())
            watch { updateWords() }
            column.addView(this)
        }
        label("1~100%. 기본 100%는 정확히 일치할 때만 적용합니다. 낮추면 오작동할 수 있습니다. 한글은 자모로 비교합니다.")
        val commands = section(true)
        fun rules() = (words() + commands()).joinToString("\n") { it.encode() }
        val saveWords = button("단어 및 치환 저장") {
            val names = terms.text.toString()
            val replacements = rules()
            val percent = similarity.text.toString().toIntOrNull()
            if (percent == null || percent !in 1..100) {
                similarity.error = "1~100 사이의 정수를 입력하세요"
                return@button
            }
            if ((words() + commands()).any { it.from.isBlank() || "=>" in it.from || (it.command && it.to.isBlank()) } ||
                runCatching { Vocabulary(names, replacements) }.isFailure) {
                Toast.makeText(this, "왼쪽 표현과 명령어의 입력 내용을 확인하세요", Toast.LENGTH_LONG).show()
            } else {
                prefs.data.edit().putString("terms", names).putString("rules", replacements).putInt("command_similarity", percent).apply()
                baseline = replacements
                updateWords()
                Toast.makeText(this, "단어를 저장했습니다", Toast.LENGTH_SHORT).show()
            }
        }
        saveWords.gravity = android.view.Gravity.CENTER
        updateWords = {
            val a = prefs.data.getString("terms", "").orEmpty()
            val dirty = terms.text.toString() != a || rules() != baseline ||
                similarity.text.toString().toIntOrNull() != prefs.data.getInt("command_similarity", 100)
            val counts = "선호 ${a.lines().count { it.isNotBlank() }}개 · 치환 ${words().size}개 · 명령어 ${commands().size}개"
            guide.words.describe(if (dirty) "저장 전 변경 있음" else counts, if (dirty) amber else muted)
            saveWords.saveState(dirty, "단어 및 치환 저장", if (a.isEmpty() && baseline.isEmpty()) "등록된 단어 없음" else "✓ 저장됨")
        }
        terms.watch { updateWords() }
        updateWords()
        savedInstanceState?.let { guide.restorePage(it.getInt("settings_page", -2)) }
    }
}
