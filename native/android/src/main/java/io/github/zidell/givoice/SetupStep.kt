package io.github.zidell.givoice

internal enum class SetupStep {
    SERVICE, MICROPHONE, ENABLE, SELECT, READY;

    companion object {
        fun next(microphone: Boolean, enabled: Boolean, keySaved: Boolean, selected: Boolean) = when {
            !keySaved -> SERVICE
            !microphone -> MICROPHONE
            !enabled -> ENABLE
            !selected -> SELECT
            else -> READY
        }
    }
}
