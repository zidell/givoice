package io.github.zidell.givoice

import android.app.Activity
import android.os.Bundle
import android.text.InputType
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
        for (name in listOf("Message", "Other", "Password", "Retry")) {
            column.addView(EditText(this).apply {
                hint = name
                contentDescription = name
                if (name == "Retry") privateImeOptions = "Givoice.simulate503"
                inputType = InputType.TYPE_CLASS_TEXT or if (name == "Password")
                    InputType.TYPE_TEXT_VARIATION_PASSWORD else InputType.TYPE_TEXT_FLAG_MULTI_LINE
            })
        }
        setContentView(column)
    }
}
