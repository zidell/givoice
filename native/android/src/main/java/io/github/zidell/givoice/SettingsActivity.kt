package io.github.zidell.givoice

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.provider.Settings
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
    private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        val alias = "givoice"
        return store.getKey(alias, null) as? SecretKey ?: KeyGenerator.getInstance("AES", "AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes("GCM").setEncryptionPaddings("NoPadding").build())
            generateKey()
        }
    }

    fun save(provider: Provider, value: String) {
        val edit = data.edit().putString("provider", provider.name)
        if (value.isNotEmpty()) {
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
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val prefs = Preferences(this)
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(40, 40, 40, 40)
            setOnApplyWindowInsetsListener { view, insets ->
                val bars = insets.getInsets(android.view.WindowInsets.Type.systemBars())
                view.setPadding(40, bars.top + 32, 40, bars.bottom + 32)
                insets
            }
        }
        setContentView(ScrollView(this).apply { addView(column) })
        fun label(title: String, size: Float = 15f) = column.addView(TextView(this).apply {
            text = title
            textSize = size
        })
        fun button(title: String, action: () -> Unit) = column.addView(Button(this).apply {
            text = title
            setOnClickListener { action() }
        })
        label("Givoice", 30f)
        label("한국어 음성 입력 · 녹음을 마치면 선택한 서비스로 음성을 전송합니다. 녹음 중 ×는 녹음을 취소하고 전송 후 ×는 결과만 무시합니다.")
        val providers = Spinner(this).apply {
            adapter = ArrayAdapter(this@SettingsActivity, android.R.layout.simple_spinner_dropdown_item,
                Provider.entries.map { it.name + " · " + it.model })
            setSelection(prefs.provider.ordinal)
        }
        column.addView(providers)
        val secret = EditText(this).apply {
            hint = "API 키 · 비워 두면 기존 키 유지"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            isSaveEnabled = false
            importantForAutofill = android.view.View.IMPORTANT_FOR_AUTOFILL_NO
        }
        column.addView(secret)
        button("서비스와 키 저장") {
            val ok = runCatching { prefs.save(Provider.entries[providers.selectedItemPosition], secret.text.toString().trim()) }.isSuccess
            secret.text.clear()
            Toast.makeText(this, if (ok) "저장했습니다" else "키 저장 실패", Toast.LENGTH_SHORT).show()
        }
        button("마이크 권한 허용") {
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
                requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 1)
            else Toast.makeText(this, "이미 허용됨", Toast.LENGTH_SHORT).show()
        }
        button("키보드 목록에서 Givoice 켜기") { startActivity(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS)) }
        val imm = requireNotNull(getSystemService(InputMethodManager::class.java))
        button("기본 키보드 선택") { imm.showInputMethodPicker() }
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
        label("선택 사항 · 접근성에서 Givoice 복귀를 켜면 일반 키보드를 닫거나 복귀 버튼을 눌러 돌아옵니다. 버튼을 길게 누르면 복귀를 취소합니다.")
        button("접근성 설정") { startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
        if (BuildConfig.DEBUG) {
            column.addView(CheckBox(this).apply {
                text = "개발용 · 녹음 후 전송 없이 고정 문장 입력"
                isChecked = prefs.data.getBoolean("offline", false)
                setOnCheckedChangeListener { _, checked -> prefs.data.edit().putBoolean("offline", checked).apply() }
            })
        }
        column.addView(EditText(this).apply { hint = "여기서 입력 테스트" })
    }
}
