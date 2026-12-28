package io.github.zidell.givoice

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.net.Uri
import android.widget.*

internal object Support {
    const val ADDRESS = "support@gitools.net"
    const val SUBJECT = "[givoice android] 진단정보 보고"

    fun populate(activity: Activity, form: LinearLayout) = with(activity) {
        val pad = (20 * resources.displayMetrics.density).toInt()
        fun note(value: String) = TextView(activity).apply {
            text = value
            textSize = 15f
            setPadding(0, pad / 2, 0, pad / 2)
            form.addView(this)
        }
        note("받는 사람  $ADDRESS\n메일 앱에서 직접 보내야 접수됩니다. 보내면 발신 이메일 주소가 개발자에게 공개됩니다.")
        val category = Spinner(activity).apply {
            adapter = ArrayAdapter(activity, android.R.layout.simple_spinner_dropdown_item,
                listOf("녹음", "음성 인식", "입력 및 전송", "키보드 전환", "앱 종료 및 멈춤", "기타"))
            setSelection(5)
            contentDescription = "문제 유형"
            form.addView(this)
        }
        note("문제 상황은 메일 앱에서 추가하세요. API 키와 실제 대화 내용은 적지 마세요.")
        val include = CheckBox(activity).apply {
            setText(R.string.include_diagnostics)
            isChecked = true
            form.addView(this)
        }
        note("기본 보고서에는 기종, 버전, 동작과 오류 코드만 포함됩니다.")
        val ranges = RadioGroup(activity).apply {
            orientation = RadioGroup.HORIZONTAL
            for (hours in listOf(1, 6, 24)) {
                val option = RadioButton(activity).apply {
                    id = android.view.View.generateViewId()
                    text = getString(R.string.diagnostic_range, hours)
                    tag = hours
                }
                addView(option, LinearLayout.LayoutParams(0, -2, 1f))
                if (hours == 1) check(option.id)
            }
            form.addView(this)
        }
        val speech = CheckBox(activity).apply {
            tag = "include_transcript"
            setText(R.string.include_transcript)
            setTextColor(amber)
            isSaveEnabled = false
            isChecked = false
            form.addView(this)
        }
        note("인식 원문과 치환 결과는 이 기기에 암호화해 최근 24시간 이내 최대 16건, 각각 앞 512자까지 보관합니다. 체크하면 선택한 기간의 문장이 복사와 메일에 포함됩니다. 개인정보가 없는지 확인하세요.")
        val buttons = LinearLayout(activity)
        val copy = Button(activity).apply { setText(R.string.copy_diagnostics) }
        val mail = Button(activity).apply {
            setText(R.string.compose_mail)
            setTextColor(android.graphics.Color.WHITE)
            backgroundTintList = android.content.res.ColorStateList.valueOf(teal)
        }
        buttons.addView(copy, LinearLayout.LayoutParams(0, -2, 1f))
        buttons.addView(mail, LinearLayout.LayoutParams(0, -2, 1f))
        form.addView(buttons)
        val preview = note("Loading...").apply {
            typeface = android.graphics.Typeface.MONOSPACE
            textSize = 12f
            setTextColor(android.graphics.Color.rgb(29, 52, 61))
            setBackgroundColor(android.graphics.Color.rgb(241, 245, 247))
            setPadding(pad / 2, pad / 2, pad / 2, pad / 2)
        }
        var snapshot: Diagnostics.Snapshot? = null
        var report: String? = null
        fun body() = "문제 유형  ${category.selectedItem}\n" +
            "앱 이름과 화면 (선택)  \n누른 버튼이나 동작  \n기대한 결과와 실제 결과  \n" +
            if (include.isChecked) "\n${report.orEmpty()}" else ""
        var revision = 0
        fun hours() = ranges.findViewById<RadioButton>(ranges.checkedRadioButtonId).tag as Int
        fun display(text: String?) {
            report = text
            preview.text = text ?: "Loading..."
            mail.isEnabled = !include.isChecked || text != null
            copy.isEnabled = mail.isEnabled
        }
        fun refresh() {
            val current = ++revision
            preview.visibility = if (include.isChecked) android.view.View.VISIBLE else android.view.View.GONE
            ranges.visibility = preview.visibility
            speech.visibility = preview.visibility
            val source = snapshot
            if (include.isChecked && speech.isChecked && source != null) {
                display(null)
                Diagnostics.withSpeech(activity, source, hours()) {
                    if (current == revision && !isDestroyed && preview.parent == form) display(it)
                }
            } else display(source?.report(hours()))
        }
        ranges.setOnCheckedChangeListener { _, _ -> refresh() }
        speech.setOnCheckedChangeListener { _, _ -> refresh() }
        include.setOnCheckedChangeListener { _, checked ->
            if (!checked) speech.isChecked = false
            refresh()
        }
        refresh()
        Diagnostics.preview(activity) {
            if (!isDestroyed && preview.parent == form) {
                snapshot = it
                refresh()
            }
        }
        fun confirm(copying: Boolean, action: () -> Unit) {
            if (!include.isChecked || !speech.isChecked) {
                action()
                return
            }
            val current = revision
            val destination = if (copying) "클립보드에 복사됩니다. 다른 앱이나 기기에서 볼 수 있습니다."
                else "메일 앱으로 전달됩니다. 보내면 $ADDRESS 주소로 전송됩니다."
            AlertDialog.Builder(activity)
                .setTitle("주의 · 음성 인식 결과 포함")
                .setMessage("최근 ${hours()}시간의 인식 원문과 치환 결과가 $destination\n\n개인정보나 비밀번호가 포함되어 있지 않은지 확인하세요.")
                .setNegativeButton("취소", null)
                .setPositiveButton(if (copying) "포함하여 복사" else "포함하여 메일 작성") { _, _ ->
                    if (current == revision && report != null && speech.isChecked && !isDestroyed) {
                        action()
                        speech.isChecked = false
                    }
                }.show()
        }
        copy.setOnClickListener {
            confirm(true) {
                val clip = ClipData.newPlainText(SUBJECT, body())
                if (speech.isChecked) clip.description.extras = android.os.PersistableBundle().apply {
                    putBoolean("android.content.extra.IS_SENSITIVE", true)
                }
                getSystemService(ClipboardManager::class.java)?.setPrimaryClip(clip)
                if (android.os.Build.VERSION.SDK_INT < 33)
                    Toast.makeText(activity, "복사했습니다", Toast.LENGTH_SHORT).show()
            }
        }
        mail.setOnClickListener {
            confirm(false) {
                val uri = Uri.parse("mailto:$ADDRESS?subject=${Uri.encode(SUBJECT)}&body=${Uri.encode(body())}")
                try {
                    startActivity(Intent(Intent.ACTION_SENDTO, uri))
                } catch (_: ActivityNotFoundException) {
                    Toast.makeText(activity, "메일 앱이 없습니다. 복사한 뒤 $ADDRESS 주소로 보내세요.", Toast.LENGTH_LONG).show()
                }
            }
        }
    }
}
