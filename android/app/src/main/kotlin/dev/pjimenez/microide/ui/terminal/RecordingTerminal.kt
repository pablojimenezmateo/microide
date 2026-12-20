package dev.pjimenez.microide.ui.terminal

import android.content.Context
import androidx.compose.runtime.Composable
import androidx.compose.ui.platform.LocalContext
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.Screen
import java.io.File

private const val RECORDING_ASSET = "recording.term"
private const val DEVICE_SHELL = "/system/bin/sh"
internal const val RECORDING_PREFETCH_LINES = 500

fun recordingAvailable(context: Context): Boolean = context.assets.list("")?.contains(RECORDING_ASSET) == true

@Composable
fun RecordingTerminal(state: AppState) {
    val context = LocalContext.current
    TerminalScreen(
        state.terminal(Screen.Recording) {
            val copy = File(context.noBackupFilesDir, RECORDING_ASSET)
            context.assets.open(RECORDING_ASSET).use { input -> copy.outputStream().use(input::copyTo) }
            TerminalNative.openRecording(copy.path, DEVICE_SHELL, "exec cat", 24, 80, RECORDING_PREFETCH_LINES)
        },
    )
}
