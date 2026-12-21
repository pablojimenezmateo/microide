package dev.pjimenez.microide.ui.terminal

import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.graphics.Typeface
import android.view.HapticFeedbackConstants
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.isImeVisible
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.net.toUri
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.LocalTerminalColors
import dev.pjimenez.microide.ui.theme.TextToggle
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.theme.UI_FONT_ASSET

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun TerminalScreen(terminal: RetainedTerminal?) {
    val context = LocalContext.current
    val colors = LocalTerminalColors.current
    var keyState by remember { mutableStateOf(TerminalKeyState()) }
    var view by remember { mutableStateOf<TerminalView?>(null) }
    val hardwareKeyboard = LocalConfiguration.current.hasHardwareKeyboard()
    val showRow = !hardwareKeyboard || TerminalSettings.keyRowWithHardwareKeyboard(context)
    if (terminal == null) {
        Line("The terminal did not open.", Tone.Error)
        return
    }
    Column(Modifier.fillMaxSize()) {
        AndroidView(
            factory = { viewContext ->
                TerminalView(
                    viewContext,
                    terminal,
                    Typeface.createFromAsset(viewContext.assets, UI_FONT_ASSET),
                    onLink = { link ->
                        try {
                            viewContext.startActivity(Intent(Intent.ACTION_VIEW, link.toUri()))
                        } catch (_: ActivityNotFoundException) {
                        }
                    },
                    onState = { keyState = it },
                    onBell = { view?.performHapticFeedback(HapticFeedbackConstants.CONFIRM) },
                ).also {
                    view = it
                    if (!hardwareKeyboard) {
                        it.post(it::showKeyboard)
                    }
                }
            },
            update = { it.setColors(colors) },
            onRelease = { it.release() },
            modifier = Modifier.weight(1f).fillMaxWidth(),
        )
        val shown = view
        if (shown != null && showRow) {
            KeyRow(
                shown,
                keyState,
                keyboardShown = WindowInsets.isImeVisible,
                onCopy = {
                    val text = shown.takeSelection()
                    context.getSystemService(ClipboardManager::class.java).setPrimaryClip(ClipData.newPlainText("terminal", text))
                },
                onPaste = {
                    context.getSystemService(ClipboardManager::class.java).primaryClip
                        ?.takeIf { it.itemCount > 0 }
                        ?.getItemAt(0)
                        ?.coerceToText(context)
                        ?.toString()
                        ?.takeIf { it.isNotEmpty() }
                        ?.let(shown::paste)
                },
            )
        }
    }
}

@Composable
fun TerminalHeaderActions() {
    val context = LocalContext.current
    if (LocalConfiguration.current.hasHardwareKeyboard()) {
        val shown = TerminalSettings.keyRowWithHardwareKeyboard(context)
        TextToggle("Key row", shown) { TerminalSettings.setKeyRowWithHardwareKeyboard(context, it) }
    }
}
