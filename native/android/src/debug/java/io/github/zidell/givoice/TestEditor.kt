package io.github.zidell.givoice

import android.app.Activity
import android.os.Bundle
import android.text.InputType
import android.text.Editable
import android.text.TextWatcher
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.Button
import android.widget.LinearLayout

// Separate from the settings screen so automation never needs to inspect credentials.
class TestEditor : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(40, 160, 40, 0)
        }
        for (name in listOf("Message", "Other", "Password", "Retry", "Send")) {
            column.addView(EditText(this).apply {
                hint = name
                contentDescription = name
                privateImeOptions = if (name == "Retry") "Givoice.simulate503" else "Givoice.offline"
                inputType = InputType.TYPE_CLASS_TEXT or if (name == "Password")
                    InputType.TYPE_TEXT_VARIATION_PASSWORD else InputType.TYPE_TEXT_FLAG_MULTI_LINE
                if (name == "Send") {
                    setSingleLine()
                    imeOptions = EditorInfo.IME_ACTION_SEND
                    var count = 0
                    var changed = 0L
                    addTextChangedListener(object : TextWatcher {
                        override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
                        override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
                        override fun afterTextChanged(s: Editable?) {
                            if (s.toString() == "Givoice 테스트") changed = android.os.SystemClock.uptimeMillis()
                        }
                    })
                    setOnEditorActionListener { field, action, _ ->
                        if (action != EditorInfo.IME_ACTION_SEND || field.text.isBlank()) false
                        else if (android.os.SystemClock.uptimeMillis() - changed < 150) true
                        else {
                            field.contentDescription = "Sent ${++count}"
                            text.clear()
                            true
                        }
                    }
                }
            })
        }
        val chat = EditText(this).apply {
            privateImeOptions = "Givoice.offline"
            hint = "Chat"
            contentDescription = "Chat"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
        }
        var clicks = 0
        column.addView(LinearLayout(this).apply {
            val toolbar = intent.getBooleanExtra("toolbar", false)
            if (toolbar) orientation = LinearLayout.VERTICAL
            if (intent.getBooleanExtra("scrollEditor", false)) {
                addView(android.widget.ScrollView(context).apply {
                    importantForAccessibility = android.view.View.IMPORTANT_FOR_ACCESSIBILITY_YES
                    chat.minLines = 6
                    addView(chat)
                }, LinearLayout.LayoutParams(-1, 155))
            } else {
                addView(chat, if (toolbar) LinearLayout.LayoutParams(-1, -2) else LinearLayout.LayoutParams(0, -2, 1f))
            }
            repeat(if (intent.getBooleanExtra("ambiguous", false)) 2 else 1) {
                addView(Button(context).apply {
                    text = "마이크"
                    chat.addTextChangedListener(object : TextWatcher {
                        override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
                        override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
                        override fun afterTextChanged(s: Editable?) {
                            text = if (s.isNullOrEmpty()) "마이크" else "전송"
                        }
                    })
                    setOnClickListener {
                        chat.contentDescription = "Chat sent ${++clicks}"
                        chat.text.clear()
                        if (toolbar) chat.post {
                            getSystemService(android.view.inputmethod.InputMethodManager::class.java)?.restartInput(chat)
                        }
                    }
                })
            }
        })
        setContentView(column)
    }
}
