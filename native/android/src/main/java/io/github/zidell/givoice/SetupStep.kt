package io.github.zidell.givoice

internal enum class SetupStep {
    MICROPHONE, ENABLE, SERVICE, SELECT, READY;

    companion object {
        fun next(microphone: Boolean, enabled: Boolean, keySaved: Boolean, selected: Boolean) = when {
            !microphone -> MICROPHONE
            !enabled -> ENABLE
            !keySaved -> SERVICE
            !selected -> SELECT
            else -> READY
        }
    }
}
