package dev.pjimenez.microide.ui.terminal

import android.view.KeyEvent
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.waitForUpOrCancellation
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.theme.GapM
import dev.pjimenez.microide.ui.theme.GlyphSize
import dev.pjimenez.microide.ui.theme.GlyphStroke
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.TouchHeight
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

data class TerminalKeyState(val armed: Int = 0, val locked: Int = 0, val selecting: Boolean = false)

private const val REPEAT_DELAY_MS = 400L
private const val REPEAT_INTERVAL_MS = 50L

private sealed interface RowKey {
    data class Send(val label: String, val keycode: Int, val repeats: Boolean = false) : RowKey

    data class Arrow(val name: String, val keycode: Int, val degrees: Float) : RowKey

    data class Modifier(val label: String, val bit: Int) : RowKey

    data class Text(val text: String) : RowKey

    data object Paste : RowKey
}

private val functionKeys = (1..12).map { RowKey.Send("F$it", KeyEvent.KEYCODE_F1 + it - 1) }

private val rowKeys: List<RowKey> = listOf(
    RowKey.Send("Esc", KeyEvent.KEYCODE_ESCAPE),
    RowKey.Send("Tab", KeyEvent.KEYCODE_TAB),
    RowKey.Modifier("Ctrl", TerminalNative.MODIFIER_CTRL),
    RowKey.Modifier("Alt", TerminalNative.MODIFIER_ALT),
    RowKey.Modifier("Shift", TerminalNative.MODIFIER_SHIFT),
    RowKey.Arrow("Left", KeyEvent.KEYCODE_DPAD_LEFT, 180f),
    RowKey.Arrow("Down", KeyEvent.KEYCODE_DPAD_DOWN, 90f),
    RowKey.Arrow("Up", KeyEvent.KEYCODE_DPAD_UP, 270f),
    RowKey.Arrow("Right", KeyEvent.KEYCODE_DPAD_RIGHT, 0f),
    RowKey.Send("Home", KeyEvent.KEYCODE_MOVE_HOME),
    RowKey.Send("End", KeyEvent.KEYCODE_MOVE_END),
    RowKey.Send("PgUp", KeyEvent.KEYCODE_PAGE_UP, repeats = true),
    RowKey.Send("PgDn", KeyEvent.KEYCODE_PAGE_DOWN, repeats = true),
    RowKey.Text("|"),
    RowKey.Text("/"),
    RowKey.Text("-"),
    RowKey.Text("~"),
    RowKey.Paste,
    RowKey.Send("Ins", KeyEvent.KEYCODE_INSERT),
    RowKey.Send("Del", KeyEvent.KEYCODE_FORWARD_DEL, repeats = true),
) + functionKeys

@Composable
fun KeyRow(
    terminal: TerminalView,
    state: TerminalKeyState,
    keyboardShown: Boolean,
    onCopy: () -> Unit,
    onPaste: () -> Unit,
) {
    val palette = LocalPalette.current
    Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier.fillMaxWidth().background(palette.chromeBackground).horizontalScroll(rememberScrollState()),
    ) {
        if (state.selecting) {
            LabelKey("Copy", onTap = onCopy)
        }
        IconKey(if (keyboardShown) "Hide keyboard" else "Show keyboard", onTap = {
            if (keyboardShown) terminal.hideKeyboard() else terminal.showKeyboard()
        }) { color -> drawKeyboard(color, keyboardShown) }
        for (key in rowKeys) {
            when (key) {
                is RowKey.Send -> LabelKey(
                    key.label,
                    onTap = { terminal.sendKey(key.keycode) },
                    onRepeat = if (key.repeats) ({ first -> if (first) terminal.sendKey(key.keycode) else terminal.repeatKey() }) else null,
                )
                is RowKey.Arrow -> IconKey(
                    key.name,
                    onTap = { terminal.sendKey(key.keycode) },
                    onRepeat = { first -> if (first) terminal.sendKey(key.keycode) else terminal.repeatKey() },
                ) { color -> drawArrow(color, key.degrees) }
                is RowKey.Modifier -> ModifierKey(
                    key.label,
                    armed = state.armed and key.bit != 0,
                    locked = state.locked and key.bit != 0,
                ) { terminal.tapModifier(key.bit) }
                is RowKey.Text -> LabelKey(key.text, onTap = { terminal.sendText(key.text) })
                RowKey.Paste -> LabelKey("Paste", onTap = onPaste)
            }
        }
    }
}

private fun Modifier.keyPress(description: String, onTap: () -> Unit, onRepeat: ((first: Boolean) -> Unit)?): Modifier {
    val tap = onTap
    val repeat = onRepeat
    return semantics {
        role = Role.Button
        contentDescription = description
        onClick { tap(); true }
    }.pointerInput(Unit) {
        coroutineScope {
            awaitEachGesture {
                awaitFirstDown(requireUnconsumed = false)
                var repeated = false
                val job = repeat?.let { send ->
                    launch {
                        delay(REPEAT_DELAY_MS)
                        repeated = true
                        send(true)
                        while (true) {
                            delay(REPEAT_INTERVAL_MS)
                            send(false)
                        }
                    }
                }
                val up = waitForUpOrCancellation()
                job?.cancel()
                if (up != null && !repeated) {
                    up.consume()
                    tap()
                }
            }
        }
    }
}

@Composable
private fun KeyBox(
    description: String,
    fill: Color,
    onTap: () -> Unit,
    onRepeat: ((first: Boolean) -> Unit)?,
    content: @Composable () -> Unit,
) {
    val tap by rememberUpdatedState(onTap)
    val repeat by rememberUpdatedState(onRepeat)
    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .heightIn(min = TouchHeight)
            .background(fill)
            .keyPress(description, { tap() }, onRepeat?.let { { first: Boolean -> repeat?.invoke(first) } })
            .padding(horizontal = GapM),
    ) {
        content()
    }
}

@Composable
private fun LabelKey(label: String, onTap: () -> Unit, onRepeat: ((first: Boolean) -> Unit)? = null) {
    val palette = LocalPalette.current
    KeyBox(label, Color.Transparent, onTap, onRepeat) { Text(label, color = palette.accent) }
}

@Composable
private fun ModifierKey(label: String, armed: Boolean, locked: Boolean, onTap: () -> Unit) {
    val palette = LocalPalette.current
    val fill = when {
        locked -> palette.textSecondary
        armed -> palette.border
        else -> Color.Transparent
    }
    val text = when {
        locked -> palette.chromeBackground
        armed -> palette.textPrimary
        else -> palette.accent
    }
    val description = when {
        locked -> "$label locked"
        armed -> "$label armed"
        else -> label
    }
    KeyBox(description, fill, onTap, null) { Text(label, color = text) }
}

@Composable
private fun IconKey(
    description: String,
    onTap: () -> Unit,
    onRepeat: ((first: Boolean) -> Unit)? = null,
    draw: DrawScope.(Color) -> Unit,
) {
    val palette = LocalPalette.current
    KeyBox(description, Color.Transparent, onTap, onRepeat) {
        Canvas(Modifier.size(GlyphSize)) { draw(palette.accent) }
    }
}

private fun DrawScope.drawArrow(color: Color, degrees: Float) {
    val stroke = GlyphStroke.toPx()
    rotate(degrees) {
        val tipX = center.x + size.height * 0.25f
        val backX = center.x - size.height * 0.15f
        drawLine(color, Offset(backX, size.height * 0.15f), Offset(tipX, center.y), stroke, StrokeCap.Round)
        drawLine(color, Offset(backX, size.height * 0.85f), Offset(tipX, center.y), stroke, StrokeCap.Round)
    }
}

private fun DrawScope.drawKeyboard(color: Color, shown: Boolean) {
    val stroke = GlyphStroke.toPx()
    val body = Size(size.width, size.height * 0.62f)
    drawRect(color, topLeft = Offset.Zero, size = body, style = Stroke(stroke))
    val dot = stroke
    for (column in 0 until 4) {
        val x = size.width * (column + 1) / 5f
        drawCircle(color, dot / 1.2f, Offset(x, body.height * 0.33f))
    }
    drawLine(color, Offset(size.width * 0.3f, body.height * 0.7f), Offset(size.width * 0.7f, body.height * 0.7f), stroke)
    val chevronY = if (shown) size.height * 0.78f else size.height * 0.98f
    val tipY = if (shown) size.height * 0.98f else size.height * 0.78f
    drawLine(color, Offset(center.x - size.height * 0.15f, chevronY), Offset(center.x, tipY), stroke, StrokeCap.Round)
    drawLine(color, Offset(center.x + size.height * 0.15f, chevronY), Offset(center.x, tipY), stroke, StrokeCap.Round)
}
