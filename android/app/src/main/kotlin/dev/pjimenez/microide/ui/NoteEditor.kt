package dev.pjimenez.microide.ui

import androidx.compose.foundation.text.input.TextFieldState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.text.TextRange
import dev.pjimenez.microide.bridge.SavedNote
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

class NoteEditor(
    val path: String,
    private val scope: CoroutineScope,
    private val read: suspend () -> Loaded<String>?,
    private val write: suspend (base: String, text: String) -> Loaded<SavedNote>?,
    private val onSaved: () -> Unit,
) {
    val content = TextFieldState()
    private val order = Mutex()
    private var base by mutableStateOf("")
    private var attaching = 0

    var isLoaded by mutableStateOf(false)
        private set
    var problem by mutableStateOf<String?>(null)
        private set
    var copy by mutableStateOf<String?>(null)
        private set

    private val text: String get() = content.text.toString()
    val hasUnsaved: Boolean get() = isLoaded && text != base
    val isAttaching: Boolean get() = attaching > 0
    val unsaved: UnsavedText? get() = if (hasUnsaved) UnsavedText(path, base, text) else null

    fun restore(unsaved: UnsavedText) {
        show(unsaved.text)
        base = unsaved.base
        isLoaded = true
    }

    fun refresh(): Job = scope.launch {
        order.withLock {
            if (hasUnsaved) {
                return@withLock
            }
            when (val note = read()) {
                null -> Unit
                is Loaded.Failed -> problem = note.message
                is Loaded.Ready -> {
                    if (!hasUnsaved) {
                        show(note.value)
                    }
                    isLoaded = true
                    problem = null
                }
            }
        }
    }

    fun save(): Job = scope.launch {
        order.withLock {
            val sent = text
            if (!hasUnsaved) {
                return@withLock
            }
            when (val done = write(base, sent)) {
                null -> Unit
                is Loaded.Failed -> problem = done.message
                is Loaded.Ready -> {
                    val saved = done.value
                    base = sent
                    problem = null
                    if (saved.copy.isNotEmpty()) {
                        copy = saved.copy
                    }
                    if (text == sent) {
                        show(saved.text)
                    }
                    onSaved()
                }
            }
        }
    }

    fun attach(store: suspend () -> Loaded<String>?): Job {
        attaching++
        return scope.launch {
            try {
                if (!isLoaded) {
                    refresh().join()
                }
                if (isLoaded) {
                    insertStored(store())
                }
            } finally {
                attaching--
            }
        }
    }

    private suspend fun insertStored(link: Loaded<String>?) = when (link) {
        null -> report("The notes are not open yet.")
        is Loaded.Failed -> report(link.message)
        is Loaded.Ready -> {
            insert(link.value)
            save().join()
        }
    }

    private fun insert(paragraph: String) = content.edit {
        val shaped = insertParagraph(toString(), selection.min, selection.max, paragraph)
        replace(0, length, shaped.text)
        selection = TextRange(shaped.start)
    }

    fun report(message: String) {
        problem = message
    }

    fun forgetCopy() {
        copy = null
    }

    private fun show(shown: String) {
        base = shown
        if (text != shown) {
            content.edit {
                val caret = selection.start.coerceAtMost(shown.length)
                replace(0, length, shown)
                selection = TextRange(caret)
            }
        }
    }
}
