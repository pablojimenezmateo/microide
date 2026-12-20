package dev.pjimenez.microide.ui.terminal

import android.content.Context
import android.content.res.Configuration
import androidx.compose.runtime.mutableStateOf
import androidx.core.content.edit

object TerminalSettings {
    private const val FILE = "terminal"
    private const val KEY_ROW_WITH_HARDWARE_KEYBOARD = "key_row_with_hardware_keyboard"
    private val keyRowWithHardwareKeyboard = mutableStateOf<Boolean?>(null)

    fun keyRowWithHardwareKeyboard(context: Context): Boolean =
        keyRowWithHardwareKeyboard.value
            ?: context.getSharedPreferences(FILE, Context.MODE_PRIVATE)
                .getBoolean(KEY_ROW_WITH_HARDWARE_KEYBOARD, false)
                .also { keyRowWithHardwareKeyboard.value = it }

    fun setKeyRowWithHardwareKeyboard(context: Context, shown: Boolean) {
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit { putBoolean(KEY_ROW_WITH_HARDWARE_KEYBOARD, shown) }
        keyRowWithHardwareKeyboard.value = shown
    }
}

fun Configuration.hasHardwareKeyboard(): Boolean =
    keyboard != Configuration.KEYBOARD_NOKEYS && hardKeyboardHidden == Configuration.HARDKEYBOARDHIDDEN_NO
