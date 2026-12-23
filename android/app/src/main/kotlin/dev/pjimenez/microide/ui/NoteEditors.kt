package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

const val MAX_KEPT_CHARACTERS = 50_000

data class UnsavedText(val path: String, val base: String, val text: String) {
    val size: Int get() = path.length + base.length + text.length
}

class NoteEditors(private val make: (String) -> NoteEditor) {
    private var kept by mutableStateOf<List<NoteEditor>>(emptyList())

    val refused: List<NoteEditor> get() = kept.filter { it.hasUnsaved && it.problem != null }

    fun open(path: String): NoteEditor {
        kept.find { it.path == path }?.let { return it }
        return make(path).also { made -> kept = kept.filter { it.hasUnsaved || it.isAttaching } + made }
    }

    fun unsaved(): List<UnsavedText> {
        var left = MAX_KEPT_CHARACTERS
        return kept.sortedBy { it.problem == null }.mapNotNull { it.unsaved }.filter { unsaved ->
            (unsaved.size <= left).also { fits -> if (fits) left -= unsaved.size }
        }
    }

    fun outlivesTheApp(editor: NoteEditor): Boolean = unsaved().any { it.path == editor.path }

    fun restore(texts: List<UnsavedText>) {
        kept = kept + texts.map { unsaved -> make(unsaved.path).also { it.restore(unsaved) } }
    }

    fun saveAll() = kept.forEach { it.save() }
}
