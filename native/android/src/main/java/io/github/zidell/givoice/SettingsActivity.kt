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

class Preferences(context: Context) {
    val data = context.getSharedPreferences("voice", Context.MODE_PRIVATE)
    val provider get() = Provider.valueOf(data.getString("provider", Provider.Groq.name)!!)
    internal fun vocabulary() = Vocabulary(data.getString("terms", "").orEmpty(), data.getString("rules", "").orEmpty())
    private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        val alias = "givoice"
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

    override fun onStart() {
        super.onStart()
        guide.start()
    }

    override fun onStop() {
        guide.stop()
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        guide.refresh()
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        if (code == 1 && results.isNotEmpty())
            guide.permissionResult(results[0] == android.content.pm.PackageManager.PERMISSION_GRANTED)
    }

    override fun onDestroy() {
        if (::catalog.isInitialized) catalog.close()
        super.onDestroy()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putString("draft_provider", catalog.provider.name)
        super.onSaveInstanceState(outState)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val prefs = Preferences(this)
        val density = resources.displayMetrics.density
        fun dp(value: Int) = (value * density).toInt()
        val accent = android.graphics.Color.rgb(15, 112, 101)
        var column = LinearLayout(this).apply {
            isFocusableInTouchMode = true
            orientation = LinearLayout.VERTICAL
            setPadding(40, 40, 40, 40)
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(android.view.WindowInsets.Type.systemBars() or android.view.WindowInsets.Type.ime())
                view.setPadding(dp(20) + bars.left, bars.top + dp(12), dp(20) + bars.right, bars.bottom + dp(16))
                insets
            }
        }
        val scroll = ScrollView(this).apply { addView(column) }
        setContentView(scroll)
        window.insetsController?.setSystemBarsAppearance(
            android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS,
            android.view.WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS)
        fun label(title: String, size: Float = 15f) = column.addView(TextView(this).apply {
            text = title
            textSize = size
            setPadding(0, dp(if (size > 16) 14 else 6), 0, dp(6))
            if (size > 16) {
                setTextColor(accent)
                setTypeface(typeface, android.graphics.Typeface.BOLD)
            }
        })
        fun button(title: String, action: () -> Unit) = column.addView(Button(this).apply {
            text = title
            isAllCaps = false
            val save = title.endsWith("저장")
            setTextColor(if (save) android.graphics.Color.WHITE else accent)
            backgroundTintList = android.content.res.ColorStateList.valueOf(
                if (save) accent else android.graphics.Color.rgb(225, 242, 238))
            setOnClickListener { action() }
        })
        label("Givoice", 30f)
        guide = SetupGuide(this, prefs, scroll, column)
        column = guide.service
        column.addView(guide.serviceHeading)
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
        column.addView(instructions)
        val issue = Button(this).apply {
            isAllCaps = false
            setTextColor(accent)
            backgroundTintList = android.content.res.ColorStateList.valueOf(android.graphics.Color.rgb(225, 242, 238))
        }
        column.addView(issue)
        val secret = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            isSaveEnabled = false
            importantForAutofill = android.view.View.IMPORTANT_FOR_AUTOFILL_NO
        }
        column.addView(secret)
        catalog = ModelPicker(this, prefs, initial, secret, column) { guide.saved(secret) }
        fun showProvider(provider: Provider) {
            instructions.text = if (provider == Provider.Groq)
                "1. 아래 버튼으로 Groq에 가입하거나 로그인하세요.\n" +
                "2. 프로젝트를 묻는다면 기본 프로젝트를 선택하세요.\n" +
                "3. ‘Create API Key’를 누르고 이름에 Givoice를 적어 키를 만드세요.\n" +
                "4. gsk_로 시작하는 키 전체를 복사한 뒤 이 앱에 붙여 넣고 저장하세요."
            else "아래 버튼으로 ${provider.name}에 로그인해 API 키를 만드세요. 키 전체를 복사한 뒤 이 앱에 붙여 넣고 저장하세요."
            issue.text = getString(R.string.issue_key, provider.name)
            issue.setOnClickListener { guide.issueKey(provider) }
        }
        showProvider(initial)
        providers.setOnCheckedChangeListener { group, id ->
            val provider = group.findViewById<RadioButton>(id).tag as Provider
            catalog.select(provider)
            showProvider(provider)
        }
        button("서비스 · 모델 · 키 저장") { catalog.save() }
        button("모델 새로고침") { catalog.refresh() }
        column = guide.options
        label("음성 입력", 22f)
        val volume = TextView(this)
        column.addView(volume)
        column.addView(SeekBar(this).apply {
            max = 100
            progress = prefs.data.getInt("cue_volume", RecordingCues.DEFAULT_VOLUME)
            volume.text = getString(R.string.cue_volume, progress)
            contentDescription = volume.text
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                    volume.text = getString(R.string.cue_volume, value)
                    bar.contentDescription = volume.text
                    if (fromUser) prefs.data.edit().putInt("cue_volume", value).apply()
                }
                override fun onStartTrackingTouch(bar: SeekBar) = Unit
                override fun onStopTrackingTouch(bar: SeekBar) = Unit
            })
        }, LinearLayout.LayoutParams.MATCH_PARENT, dp(48))
        fun option(name: String, title: String) {
            column.addView(CheckBox(this).apply {
                text = title
                isChecked = prefs.data.getBoolean(name, false)
                setOnCheckedChangeListener { _, checked -> prefs.data.edit().putBoolean(name, checked).apply() }
            })
        }
        option("auto_send", "인식 후 자동 엔터")
        label("표준 전송을 우선합니다. Givoice 복귀 접근성 서비스를 켜면 여러 줄 또는 메시지 입력칸 옆의 전송 버튼도 사용할 수 있습니다. 이때 입력 내용이 인식한 문장과 일치해야 합니다. 일반 입력칸은 Enter로 동작합니다.")
        option("continuous", "녹음 중 ‘계속’ 버튼 표시")
        label("‘계속’을 누르면 지금까지 말한 내용을 입력하고 곧바로 다음 녹음을 시작합니다.")
        label("입력기 설정", 22f)
        label("×를 누르거나 화면을 끄면 녹음과 전송을 취소합니다. 이미 서버에 도착한 음성은 회수할 수 없습니다.")
        button("마이크 권한 관리") { guide.microphone() }
        button("키보드 목록 열기") { guide.keyboards() }
        button("기본 키보드 선택") { guide.choose() }
        button("⌨ 버튼으로 열 키보드 지정") {
            val choices = typingKeyboards()
            if (choices.isEmpty()) {
                Toast.makeText(this, "먼저 일반 키보드를 활성화하세요", Toast.LENGTH_SHORT).show()
            } else {
                android.app.AlertDialog.Builder(this)
                    .setItems(choices.map { it.loadLabel(packageManager) }.toTypedArray()) { _, index ->
                        prefs.data.edit().putString("keyboard", choices[index].id).apply()
                    }.show()
            }
        }
        if (BuildConfig.DEBUG) {
            column.addView(CheckBox(this).apply {
                text = "개발용 · 녹음 후 전송 없이 고정 문장 입력"
                isChecked = prefs.data.getBoolean("offline", false)
                setOnCheckedChangeListener { _, checked ->
                    prefs.data.edit().putBoolean("offline", checked).apply()
                    guide.refresh()
                }
            })
        }
        label("단어 설정", 22f)
        label("인식 단어는 녹음과 함께 서비스로 보냅니다. 치환 규칙은 이 기기에서만 적용합니다.")
        fun editor(name: String, example: String) = EditText(this).apply {
            hint = example
            minLines = 2
            maxLines = 6
            gravity = android.view.Gravity.TOP
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
            setText(prefs.data.getString(name, ""))
            column.addView(this)
        }
        val terms = editor("terms", "인식 단어 · 한 줄에 하나씩")
        val rules = editor("rules", "치환 단어 · 한 줄에 하나씩\n지보이스 => Givoice")
        button("단어 저장") {
            val names = terms.text.toString()
            val replacements = rules.text.toString()
            if (runCatching { Vocabulary(names, replacements) }.isFailure) {
                rules.error = "각 줄을 원문 => 바꿀 말 형식으로 입력하세요"
            } else {
                prefs.data.edit().putString("terms", names).putString("rules", replacements).apply()
                Toast.makeText(this, "단어를 저장했습니다", Toast.LENGTH_SHORT).show()
            }
        }
    }
}
