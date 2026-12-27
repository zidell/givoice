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

    fun show(activity: Activity) = with(activity) {
        val pad = (20 * resources.displayMetrics.density).toInt()
        val form = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad / 2, pad, pad)
        }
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
        val preview = note("기록 불러오는 중…")
        var report: String? = null
        fun body() = "문제 유형  ${category.selectedItem}\n발생 상황  \n" +
            if (include.isChecked) "\n${report.orEmpty()}" else ""
        val dialog = AlertDialog.Builder(activity)
            .setTitle("오류 신고하기")
            .setView(ScrollView(activity).apply { addView(form) })
            .setNegativeButton("닫기", null)
            .setNeutralButton("복사", null)
            .setPositiveButton("메일 작성", null)
            .show()
        val mail = dialog.getButton(AlertDialog.BUTTON_POSITIVE)
        val copy = dialog.getButton(AlertDialog.BUTTON_NEUTRAL)
        fun refresh() {
            preview.visibility = if (include.isChecked) android.view.View.VISIBLE else android.view.View.GONE
            mail.isEnabled = !include.isChecked || report != null
            copy.isEnabled = mail.isEnabled
        }
        include.setOnCheckedChangeListener { _, _ -> refresh() }
        refresh()
        Diagnostics.preview(activity) {
            if (dialog.isShowing && !isDestroyed) {
                report = it
                preview.text = it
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
