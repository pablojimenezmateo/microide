package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshots.Snapshot
import kotlinx.coroutines.Job

const val MAX_KEPT_CHARACTERS = 50_000

data class UnsavedText(val path: String, val base: String, val text: String) {
    val size: Int get() = path.length + base.length + text.length
}

class NoteEditors(private val make: (String) -> NoteEditor) {
    private var kept by mutableStateOf<List<NoteEditor>>(emptyList())

    val withNotice: List<NoteEditor> get() = kept.filter { it.hasNotice }

    fun shown(path: String): NoteEditor? = kept.find { it.path == path && !it.isGone }

    fun open(path: String): NoteEditor = shown(path) ?: make(path).also { made -> kept = kept.filter { it.mustStay } + made }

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

    fun follow(from: String, to: String?) = Snapshot.withMutableSnapshot {
        for (editor in kept.filter { it.path == from || it.path.startsWith("$from/") }) {
            if (to == null) editor.letGo() else editor.moveTo(to + editor.path.removePrefix(from))
        }
    }

    fun saveAll(): List<Job> = kept.map { it.save() }
}
