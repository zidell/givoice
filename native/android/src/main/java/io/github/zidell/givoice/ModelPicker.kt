package io.github.zidell.givoice

import android.app.Activity
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.TextWatcher
import android.view.View
import android.widget.*

internal class ModelPicker(
    private val activity: Activity,
    private val prefs: Preferences,
    initial: Provider,
    private val secret: EditText,
    column: LinearLayout,
    private val saved: () -> Unit
) {
    private val models = Spinner(activity).apply { contentDescription = "음성 인식 모델 선택" }
    private val defaultHintColors = secret.hintTextColors
    private val status = TextView(activity)
    private val liveNotice = TextView(activity).apply {
        text = "실시간 전사 · 입력기 설정에서 커서 입력과 버블 표시 방식을 선택할 수 있습니다."
        visibility = View.GONE
    }
    private val clean = CheckBox(activity).apply {
        text = "군더더기 말 제거"
        isChecked = prefs.model(Provider.ElevenLabs).noVerbatim
    }
    private val worker = RequestWorker()
    private val main = Handler(Looper.getMainLooper())
    private val drafts = mutableMapOf<Provider, String>()
    private var revision = 0
    var provider = initial
        private set
    private var placeholder = false
    private val selected get() = models.selectedItem as? String
    private val delayed = Runnable { refresh() }
    var onStateChange: () -> Unit = {}
    val isLive get() = choice() in provider.liveModels()
    val keyStored get() = prefs.data.contains(provider.name)
    val hasKey get() = secret.text.isNotBlank() || keyStored
    val changed get() = secret.text.isNotBlank() || provider != prefs.provider ||
        choice() != prefs.model(provider).id ||
        (provider == Provider.ElevenLabs && prefs.model(provider).noVerbatim != clean.isChecked)

    private fun listener(action: (Int) -> Unit) = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(parent: AdapterView<*>, view: View?, pos: Int, id: Long) = action(pos)
        override fun onNothingSelected(parent: AdapterView<*>) = Unit
    }

    init {
        column.addView(models)
        column.addView(status)
        column.addView(liveNotice)
        column.addView(clean)
        clean.setOnCheckedChangeListener { _, _ -> onStateChange() }
        models.onItemSelectedListener = listener {
            liveNotice.visibility = if (selected in provider.liveModels()) View.VISIBLE else View.GONE
            clean.visibility = if (provider == Provider.ElevenLabs &&
                ModelChoice(selected.orEmpty()).supportsNoVerbatim) View.VISIBLE else View.GONE
            onStateChange()
        }
        secret.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
            override fun afterTextChanged(s: Editable) {
                worker.cancel()
                revision++
                main.removeCallbacks(delayed)
                status.text = "키 변경 후 모델을 확인합니다."
                main.postDelayed(delayed, 700)
                onStateChange()
            }
        })
        showStored()
    }

    fun select(next: Provider) {
        if (provider == next) return
        choice()?.let { drafts[provider] = it }
        provider = next
        secret.text.clear()
        secret.error = null
        showStored()
        onStateChange()
    }

    private fun choice() = selected?.takeUnless { placeholder && models.selectedItemPosition == 0 }

    private fun display(ids: List<String>, wanted: String) {
        // The catalog lists file models; realtime ones are added here.
        val choices = (ids + provider.liveModels()).distinct()
        placeholder = wanted !in choices
        val entries = if (placeholder) listOf("모델을 선택하세요") + choices else choices
        models.adapter = ArrayAdapter(activity, android.R.layout.simple_spinner_dropdown_item, entries)
        models.setSelection(entries.indexOf(wanted).coerceAtLeast(0))
        onStateChange()
    }

    private fun updateKeyHint() {
        // Only the service prefix is public. Never put a stored credential into the editor.
        if (prefs.data.contains(provider.name)) {
            secret.hint = activity.getString(R.string.key_saved, provider.keyMask)
            secret.setHintTextColor(android.graphics.Color.rgb(20, 152, 132))
        } else {
            secret.setHint(R.string.key_missing)
            secret.setHintTextColor(defaultHintColors)
        }
    }

    private fun showStored() {
        updateKeyHint()
        val wanted = drafts[provider] ?: prefs.model(provider).id
        display(listOf(wanted), wanted)
        refresh()
    }

    fun refresh() {
        main.removeCallbacks(delayed)
        worker.cancel()
        val request = ++revision
        val source = provider
        val draft = secret.text.toString().trim()
        if (source != Provider.ElevenLabs && !source.matches(draft) &&
            (draft.isNotEmpty() || !prefs.data.contains(source.name))) {
            status.setText(R.string.models_need_key)
            return
        }
        status.setText(R.string.models_loading)
        worker.execute { exchange ->
            val result = runCatching {
                val key = if (source == Provider.ElevenLabs) "" else draft.ifEmpty { prefs.token(source) }
                ModelCatalog.fetch(source, key, exchange)
            }
            if (exchange.cancelled) return@execute
            main.post {
                if (request != revision || activity.isDestroyed) return@post
                val ids = result.getOrNull()
                if (ids == null) {
                    val code = (result.exceptionOrNull() as? ServiceFailure)?.status
                    status.text = if (code == null) activity.getString(R.string.models_error)
                        else activity.getString(R.string.models_http_error, code)
                } else {
                    val wanted = choice() ?: prefs.model(source).id
                    display(ids, wanted)
                    status.text = if (placeholder) "$wanted 모델이 없습니다. 전사 모델을 선택하세요."
                        else "전사 모델 ${models.count}개"
                }
            }
        }
    }

    fun save() {
        val key = secret.text.toString().trim()
        if (key.isEmpty() && !prefs.data.contains(provider.name)) {
            secret.error = "처음 연결할 때는 서비스에서 발급받은 API 키를 붙여 넣으세요"
            secret.requestFocus()
            return
        }
        val id = choice() ?: return toast("전사 모델을 선택하세요")
        if (key.isNotEmpty() && !provider.matches(key)) {
            secret.error = "선택한 서비스의 API 키를 확인하세요"
            return
        }
        if (runCatching { prefs.save(provider, key, ModelChoice(id, clean.isChecked)) }.isFailure) {
            return toast("저장 실패")
        }
        secret.text.clear()
        updateKeyHint()
        refresh()
        saved()
        onStateChange()
        toast("저장했습니다")
    }

    private fun toast(message: String) = Toast.makeText(activity, message, Toast.LENGTH_SHORT).show()

    fun close() {
        revision++
        main.removeCallbacksAndMessages(null)
        worker.close()
    }
}
