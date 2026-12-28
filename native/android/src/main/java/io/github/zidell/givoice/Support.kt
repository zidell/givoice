package io.github.zidell.givoice

import android.app.Activity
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
        note("기종, 버전, 동작과 오류 종류만 포함합니다. 음성, 입력한 글, 사용한 앱 이름, API 키는 기록하지 않습니다.")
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
        fun refresh() {
            preview.visibility = if (include.isChecked) android.view.View.VISIBLE else android.view.View.GONE
            ranges.visibility = preview.visibility
            val hours = ranges.findViewById<RadioButton>(ranges.checkedRadioButtonId).tag as Int
            report = snapshot?.report(hours)
            preview.text = report ?: "Loading..."
            mail.isEnabled = !include.isChecked || report != null
            copy.isEnabled = mail.isEnabled
        }
        ranges.setOnCheckedChangeListener { _, _ -> refresh() }
        include.setOnCheckedChangeListener { _, _ -> refresh() }
        refresh()
        Diagnostics.preview(activity) {
            if (!isDestroyed && preview.parent == form) {
                snapshot = it
                refresh()
            }
        }
        copy.setOnClickListener {
            getSystemService(ClipboardManager::class.java)?.setPrimaryClip(ClipData.newPlainText(SUBJECT, body()))
            if (android.os.Build.VERSION.SDK_INT < 33)
                Toast.makeText(activity, "복사했습니다", Toast.LENGTH_SHORT).show()
        }
        mail.setOnClickListener {
            val uri = Uri.parse("mailto:$ADDRESS?subject=${Uri.encode(SUBJECT)}&body=${Uri.encode(body())}")
            try {
                startActivity(Intent(Intent.ACTION_SENDTO, uri))
            } catch (_: ActivityNotFoundException) {
                Toast.makeText(activity, "메일 앱이 없습니다. 복사한 뒤 $ADDRESS 주소로 보내세요.", Toast.LENGTH_LONG).show()
            }
        }
    }
}
