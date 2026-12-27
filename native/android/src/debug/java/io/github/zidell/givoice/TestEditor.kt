package io.github.zidell.givoice

import android.app.Activity
import android.os.Bundle
import android.text.InputType
import android.view.inputmethod.EditorInfo
import android.widget.EditText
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
                if (name == "Retry") privateImeOptions = "Givoice.simulate503"
                inputType = InputType.TYPE_CLASS_TEXT or if (name == "Password")
                    InputType.TYPE_TEXT_VARIATION_PASSWORD else InputType.TYPE_TEXT_FLAG_MULTI_LINE
                if (name == "Send") {
                    setSingleLine()
                    imeOptions = EditorInfo.IME_ACTION_SEND
                    var count = 0
                    setOnEditorActionListener { field, action, _ ->
                        if (action != EditorInfo.IME_ACTION_SEND || field.text.isBlank()) false
                        else {
                            field.contentDescription = "Sent ${++count}"
                            text.clear()
                            true
                        }
                    }
                }
            })
        }
        setContentView(column)
    }
}
