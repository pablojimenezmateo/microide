package dev.pjimenez.microide.ui

import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.sizeIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.LinkAnnotation
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextDecoration
import androidx.compose.ui.text.withLink
import androidx.compose.ui.text.withStyle
import dev.pjimenez.microide.bridge.BlockKind
import dev.pjimenez.microide.bridge.BlockMarker
import dev.pjimenez.microide.bridge.NoteBlock
import dev.pjimenez.microide.bridge.NoteRun
import dev.pjimenez.microide.ui.theme.GapL
import dev.pjimenez.microide.ui.theme.GapM
import dev.pjimenez.microide.ui.theme.GapS
import dev.pjimenez.microide.ui.theme.Hairline
import dev.pjimenez.microide.ui.theme.Line
import dev.pjimenez.microide.ui.theme.LocalPalette
import dev.pjimenez.microide.ui.theme.MarkSize
import dev.pjimenez.microide.ui.theme.Palette
import dev.pjimenez.microide.ui.theme.Tone
import dev.pjimenez.microide.ui.theme.TouchHeight
import dev.pjimenez.microide.ui.theme.Type
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

private const val MAX_IMAGE_PIXELS = 4_000_000L

fun opensOutside(link: String): Boolean = listOf("https://", "http://", "mailto:").any { link.startsWith(it, ignoreCase = true) }

fun sampleSize(width: Int, height: Int): Int {
    var size = 1
    while (width.toLong() / size * (height.toLong() / size) > MAX_IMAGE_PIXELS) {
        size *= 2
    }
    return size
}

private fun loadImage(path: String): ImageBitmap? {
    val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeFile(path, bounds)
    if (bounds.outWidth <= 0 || bounds.outHeight <= 0) {
        return null
    }
    val options = BitmapFactory.Options().apply { inSampleSize = sampleSize(bounds.outWidth, bounds.outHeight) }
    return BitmapFactory.decodeFile(path, options)?.asImageBitmap()
}

@Composable
fun NoteScreen(notes: NotesPlace, path: String) {
    var blocks by remember(path) { mutableStateOf<Loaded<List<NoteBlock>>?>(null) }
    var problem by remember(path) { mutableStateOf<String?>(null) }
    val scope = rememberCoroutineScope()
    LaunchedEffect(path, notes.revision) { blocks = notes.read { it.read(path).blocks } }
    Column {
        problem?.let { Column(Modifier.padding(horizontal = GapL)) { Line(it, Tone.Error) } }
        when (val current = blocks) {
            null -> Unit
            is Loaded.Failed -> Column(Modifier.padding(GapL)) { Line(current.message, Tone.Error) }
            is Loaded.Ready -> NoteBlocks(current.value) { block ->
                scope.launch { problem = notes.change { it.toggleTask(path, block.sourceLine, block.sourceText) } }
            }
        }
    }
}

@Composable
fun NoteBlocks(blocks: List<NoteBlock>, onToggle: (NoteBlock) -> Unit) {
    LazyColumn(contentPadding = PaddingValues(GapL), verticalArrangement = Arrangement.spacedBy(GapM)) {
        if (blocks.isEmpty()) {
            item { Line("This note is empty.", Tone.Muted) }
        }
        items(blocks) { block ->
            Row(Modifier.padding(start = GapL * (block.quote + (block.indent - 1).coerceAtLeast(0)))) {
                Marker(block, onToggle) { Block(block) }
            }
        }
    }
}

@Composable
private fun Marker(block: NoteBlock, onToggle: (NoteBlock) -> Unit, content: @Composable () -> Unit) {
    val palette = LocalPalette.current
    when (block.marker) {
        BlockMarker.None -> Column(if (block.indent > 0) Modifier.padding(start = GapL) else Modifier) { content() }
        BlockMarker.Bullet, BlockMarker.Ordered -> Row(horizontalArrangement = Arrangement.spacedBy(GapM)) {
            Text(if (block.marker == BlockMarker.Bullet) "•" else "${block.ordinal}.", color = palette.textMuted)
            content()
        }
        BlockMarker.TaskOpen, BlockMarker.TaskDone -> {
            val isDone = block.marker == BlockMarker.TaskDone
            val line = with(LocalDensity.current) { Type.Body.lineHeight.toDp() }
            Row(
                Modifier
                    .fillMaxWidth()
                    .sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)
                    .toggleable(isDone, role = Role.Checkbox) { onToggle(block) }
                    .padding(vertical = (TouchHeight - line) / 2),
                horizontalArrangement = Arrangement.spacedBy(GapM),
            ) {
                Box(Modifier.padding(top = (line - MarkSize) / 2).size(MarkSize).border(Hairline, palette.textMuted).padding(GapS)) {
                    if (isDone) {
                        Box(Modifier.fillMaxSize().background(palette.accent))
                    }
                }
                content()
            }
        }
    }
}

@Composable
private fun Block(block: NoteBlock) {
    val palette = LocalPalette.current
    when (block.kind) {
        BlockKind.Paragraph -> Text(
            block.lines.annotated(palette),
            color = if (block.quote > 0) palette.textSecondary else palette.textPrimary,
            style = Type.Body,
        )
        BlockKind.Heading -> Text(
            block.lines.annotated(palette),
            color = palette.textPrimary,
            style = when (block.level) {
                1 -> Type.Heading1
                2 -> Type.Heading2
                else -> Type.Body
            },
        )
        BlockKind.Code, BlockKind.FrontMatter -> Text(
            block.lines.annotated(palette),
            Modifier.fillMaxWidth().background(palette.surfaceRaised).horizontalScroll(rememberScrollState()).padding(GapM),
            color = palette.textPrimary,
            softWrap = false,
            style = Type.Caption,
        )
        BlockKind.Rule -> Box(Modifier.fillMaxWidth().height(Hairline).background(palette.border))
        BlockKind.Table -> Table(block)
        BlockKind.Image -> Picture(block)
    }
}

@Composable
private fun Table(block: NoteBlock) {
    val palette = LocalPalette.current
    Column(Modifier.border(Hairline, palette.border)) {
        block.lines.chunked(block.aligns.size.coerceAtLeast(1)).forEachIndexed { at, cells ->
            Row(Modifier.fillMaxWidth()) {
                cells.forEachIndexed { column, cell ->
                    Text(
                        listOf(cell).annotated(palette),
                        Modifier.weight(1f).padding(GapM),
                        color = palette.textPrimary,
                        fontWeight = if (at == 0) FontWeight.Bold else null,
                        textAlign = when (block.aligns[column]) {
                            "center" -> TextAlign.Center
                            "right" -> TextAlign.End
                            else -> TextAlign.Start
                        },
                    )
                }
            }
        }
    }
}

@Composable
private fun Picture(block: NoteBlock) {
    val name = block.lines.joinToString(" ") { line -> line.joinToString("") { it.text } }
    val picture by produceState<Loaded<ImageBitmap?>?>(null, block.image) {
        value = withContext(Dispatchers.IO) { load { if (block.image.isEmpty()) null else loadImage(block.image) } }
    }
    val bitmap = (picture as? Loaded.Ready)?.value
    when {
        bitmap != null -> Image(bitmap, contentDescription = name)
        picture != null -> Line(if (name.isEmpty()) "Image not found" else "Image not found: $name", Tone.Muted, small = true)
    }
}

fun List<List<NoteRun>>.annotated(palette: Palette): AnnotatedString = buildAnnotatedString {
    forEachIndexed { at, line ->
        if (at > 0) {
            append('\n')
        }
        line.forEach { run ->
            val plain = SpanStyle(
                fontWeight = if (run.strong) FontWeight.Bold else null,
                fontStyle = if (run.emphasis) FontStyle.Italic else null,
                textDecoration = if (run.strike) TextDecoration.LineThrough else null,
            )
            val filled = if (run.code) plain.copy(background = palette.surfaceRaised) else plain
            withStyle(if (run.link.isEmpty()) filled else filled.copy(color = palette.accent)) {
                if (opensOutside(run.link)) {
                    withLink(LinkAnnotation.Url(run.link)) { append(run.text) }
                } else {
                    append(run.text)
                }
            }
        }
    }
}
