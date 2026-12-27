package dev.pjimenez.microide.ui.theme

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.sizeIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBars
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.input.TextFieldLineLimits
import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.DpSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.em
import androidx.compose.ui.text.style.TextIndent
import android.content.ClipData
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.ClipEntry
import androidx.compose.ui.platform.LocalClipboard
import kotlinx.coroutines.launch

val TouchHeight = 48.dp
val GapS = 4.dp
val GapM = 8.dp
val GapL = 16.dp
val AccentBar = 2.dp
val Hairline = 1.dp
val MarkSize = 18.dp
val GlyphSize = DpSize(22.dp, 16.dp)
val GlyphStroke = 1.5.dp

@Composable
private fun pressed(source: MutableInteractionSource): Boolean = source.collectIsPressedAsState().value

@Composable
fun Header(title: String, back: (() -> Unit)?, actions: @Composable RowScope.() -> Unit = {}) {
    val palette = LocalPalette.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .background(palette.chromeBackground)
            .windowInsetsPadding(WindowInsets.statusBars)
            .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
            .padding(horizontal = GapS),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (back != null) {
            TextAction("Back", onClick = back)
        }
        Text(
            title,
            color = palette.chromeText,
            style = Type.Body,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f).padding(horizontal = GapM).semantics { heading() },
        )
        actions()
    }
}

@Composable
fun PrimaryAction(label: String, enabled: Boolean = true, onClick: () -> Unit) {
    val palette = LocalPalette.current
    val source = remember { MutableInteractionSource() }
    val fill = when {
        !enabled -> palette.surfaceRaised
        pressed(source) -> palette.primaryPressed
        else -> palette.accent
    }
    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
            .background(fill)
            .clickable(source, indication = null, enabled = enabled, role = Role.Button, onClick = onClick)
            .padding(horizontal = GapL),
    ) {
        Text(label, color = if (enabled) palette.chromeBackground else palette.textMuted)
    }
}

@Composable
fun TextAction(label: String, enabled: Boolean = true, onClick: () -> Unit) {
    val palette = LocalPalette.current
    val source = remember { MutableInteractionSource() }
    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
            .background(if (enabled && pressed(source)) palette.rowHighlight else Color.Transparent)
            .clickable(source, indication = null, enabled = enabled, role = Role.Button, onClick = onClick)
            .padding(horizontal = GapM),
    ) {
        Text(label, color = if (enabled) palette.accent else palette.textDisabled)
    }
}

@Composable
fun TextToggle(label: String, on: Boolean, onChange: (Boolean) -> Unit) {
    val palette = LocalPalette.current
    val source = remember { MutableInteractionSource() }
    Box(
        contentAlignment = Alignment.CenterStart,
        modifier = Modifier
            .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
            .background(if (on || pressed(source)) palette.rowHighlight else Color.Transparent)
            .toggleable(on, source, indication = null, role = Role.Switch, onValueChange = onChange)
            .padding(horizontal = GapM),
    ) {
        Text(label, color = if (on) palette.textPrimary else palette.textMuted)
    }
}

@Composable
fun <T : Any> PickOne(options: List<Pair<T, String>>, chosen: T?, onPick: (T) -> Unit) {
    val palette = LocalPalette.current
    Row(Modifier.selectableGroup()) {
        for ((value, label) in options) {
            val source = remember { MutableInteractionSource() }
            val isChosen = value == chosen
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                modifier = Modifier
                    .width(IntrinsicSize.Max)
                    .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
                    .background(if (pressed(source)) palette.rowHighlight else Color.Transparent)
                    .selectable(isChosen, source, indication = null, role = Role.RadioButton, onClick = { onPick(value) }),
            ) {
                Box(Modifier.heightIn(min = TouchHeight - AccentBar).padding(horizontal = GapL), contentAlignment = Alignment.Center) {
                    Text(label, color = if (isChosen) palette.textPrimary else palette.textSecondary)
                }
                Box(Modifier.height(AccentBar).fillMaxWidth().background(if (isChosen) palette.accent else Color.Transparent))
            }
        }
    }
}

@Composable
fun Field(label: String, state: TextFieldState, keyboard: KeyboardType = KeyboardType.Text, multiline: Boolean = false) {
    val palette = LocalPalette.current
    val source = remember { MutableInteractionSource() }
    val focused by source.collectIsFocusedAsState()
    Column(verticalArrangement = Arrangement.spacedBy(GapS)) {
        Text(label, color = palette.textSecondary, style = Type.Caption, modifier = Modifier.clearAndSetSemantics {})
        BasicTextField(
            state = state,
            lineLimits = if (multiline) TextFieldLineLimits.MultiLine(maxHeightInLines = 8) else TextFieldLineLimits.SingleLine,
            interactionSource = source,
            keyboardOptions = KeyboardOptions(keyboardType = keyboard),
            textStyle = Type.Body.copy(color = palette.textPrimary),
            cursorBrush = SolidColor(palette.accent),
            modifier = Modifier
                .fillMaxWidth()
                .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
                .semantics { contentDescription = label }
                .background(palette.surfaceBackground)
                .border(Hairline, if (focused) palette.accent else palette.border)
                .padding(horizontal = GapM, vertical = GapL - GapS),
        )
    }
}

@Composable
fun Line(text: String, tone: Tone = Tone.Default, small: Boolean = false) {
    Text(
        text,
        color = LocalPalette.current.tone(tone),
        style = if (small) Type.Small else Type.Caption,
    )
}

@Composable
fun SectionTitle(text: String) {
    Text(
        text,
        color = LocalPalette.current.textSecondary,
        style = Type.Caption,
        modifier = Modifier.padding(top = GapM).semantics { heading() },
    )
}

private val HangingIndent = 1.2.em

@Composable
fun CodeBlock(text: String) {
    val palette = LocalPalette.current
    SelectionContainer {
        Text(
            text,
            color = palette.textPrimary,
            style = Type.Small.copy(textIndent = TextIndent(restLine = HangingIndent)),
            modifier = Modifier.fillMaxWidth().background(palette.surfaceBackground).padding(GapM),
        )
    }
}

@Composable
fun ListRow(onClick: () -> Unit, content: @Composable () -> Unit) {
    val palette = LocalPalette.current
    val source = remember { MutableInteractionSource() }
    Column(
        verticalArrangement = Arrangement.spacedBy(GapS, Alignment.CenterVertically),
        modifier = Modifier
            .fillMaxWidth()
            .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
            .background(if (pressed(source)) palette.rowHighlight else Color.Transparent)
            .clickable(source, indication = null, role = Role.Button, onClick = onClick)
            .padding(horizontal = GapL, vertical = GapM + GapS),
    ) {
        content()
    }
    Box(Modifier.fillMaxWidth().height(Hairline).background(palette.border))
}

@Composable
fun Page(content: @Composable ColumnScope.() -> Unit) {
    Column(
        verticalArrangement = Arrangement.spacedBy(GapM),
        modifier = Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(GapL),
        content = content,
    )
}

@Composable
fun CopyAction(what: String, text: String) {
    val clipboard = LocalClipboard.current
    val scope = rememberCoroutineScope()
    TextAction("Copy") { scope.launch { clipboard.setClipEntry(ClipEntry(ClipData.newPlainText(what, text))) } }
}

@Composable
fun Question(question: String, confirm: String, problem: String? = null, onConfirm: () -> Unit, onKeep: () -> Unit) {
    Line(question)
    if (problem != null) {
        Line(problem, Tone.Error)
    }
    Row {
        TextAction(confirm, onClick = onConfirm)
        TextAction("Keep", onClick = onKeep)
    }
}

@Composable
fun AskFirst(label: String, question: String, confirm: String, onConfirm: () -> Unit) {
    var asking by remember { mutableStateOf(false) }
    if (!asking) {
        TextAction("$label…") { asking = true }
        return
    }
    Question(
        question,
        confirm,
        onConfirm = {
            asking = false
            onConfirm()
        },
        onKeep = { asking = false },
    )
}
