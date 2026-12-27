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

private const val NOT_OPEN = "The notes are not open yet."

class NoteEditor(
    path: String,
    private val scope: CoroutineScope,
    private val read: suspend (NoteEditor) -> Loaded<String>?,
    private val write: suspend (NoteEditor, base: String, text: String) -> Loaded<SavedNote>?,
    private val wasSaved: suspend (NoteEditor, UnsavedText) -> Loaded<Boolean>?,
    private val onSaved: () -> Unit,
) {
    var path by mutableStateOf(path)
        private set
    var isGone by mutableStateOf(false)
        private set
    val content = TextFieldState()
    private val order = Mutex()
    private var base by mutableStateOf("")
    private var attaching = 0
    private var restored: UnsavedText? = null

    var isLoaded by mutableStateOf(false)
        private set
    var problem by mutableStateOf<String?>(null)
        private set
    var pictureProblem by mutableStateOf<String?>(null)
        private set
    var copy by mutableStateOf<String?>(null)
        private set

    private val text: String get() = content.text.toString()
    val hasUnsaved: Boolean get() = isLoaded && !isGone && text != base
    val isRefused: Boolean get() = hasUnsaved && problem != null
    val hasNotice: Boolean get() = !isGone && (isRefused || pictureProblem != null || copy != null)
    val mustStay: Boolean get() = !isGone && (hasUnsaved || attaching > 0 || hasNotice)
    val unsaved: UnsavedText? get() = if (hasUnsaved) UnsavedText(path, base, text) else null

    fun restore(unsaved: UnsavedText) {
        show(unsaved.text)
        base = unsaved.base
        isLoaded = true
        restored = unsaved
    }

    fun refresh(): Job = scope.launch {
        order.withLock {
            if (!hasUnsaved) {
                showWhatIsOnDisk()
            }
        }
    }

    private suspend fun showWhatIsOnDisk() {
        when (val note = read(this)) {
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

    fun save(): Job = scope.launch {
        order.withLock {
            if (!hasUnsaved || !knowsWhatWasSaved()) {
                return@withLock
            }
            if (!hasUnsaved) {
                showWhatIsOnDisk()
                return@withLock
            }
            val sent = text
            when (val done = write(this@NoteEditor, base, sent)) {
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

    private suspend fun knowsWhatWasSaved(): Boolean {
        val kept = restored ?: return true
        val landed = wasSaved(this, kept) ?: return false
        restored = null
        if (landed == Loaded.Ready(true)) {
            base = kept.text
        }
        return true
    }

    fun attach(store: suspend () -> Loaded<String>?): Job {
        attaching++
        pictureProblem = null
        return scope.launch {
            try {
                if (!isLoaded) {
                    refresh().join()
                }
                if (isLoaded) {
                    insertStored(store())
                } else {
                    reportPicture(problem ?: NOT_OPEN)
                }
            } finally {
                attaching--
            }
        }
    }

    private suspend fun insertStored(link: Loaded<String>?) = when (link) {
        null -> reportPicture(NOT_OPEN)
        is Loaded.Failed -> reportPicture(link.message)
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

    fun reportPicture(message: String) {
        pictureProblem = message
    }

    fun forgetPictureProblem() {
        pictureProblem = null
    }

    fun moveTo(moved: String) {
        path = moved
    }

    fun letGo() {
        isGone = true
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
