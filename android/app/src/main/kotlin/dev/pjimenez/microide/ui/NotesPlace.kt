package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.bridge.SavedNote
import dev.pjimenez.microide.bridge.childPath
import dev.pjimenez.microide.bridge.holds
import dev.pjimenez.microide.bridge.parentOf
import java.util.concurrent.Executors
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class NotesPlace {
    private val executor = Executors.newSingleThreadExecutor { Thread(it, "notes") }
    private val worker = executor.asCoroutineDispatcher()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private var openedOnWorker: Notes? = null
    private var notes: Notes? = null
    private var wake: WakeWatch? = null
    private var starting = false
    private var pulled by mutableLongStateOf(0)
    private var changed by mutableIntStateOf(0)

    var problem by mutableStateOf<String?>(null)
        private set
    var sync by mutableStateOf<NotesStatus?>(null)
        private set
    var syncProblem by mutableStateOf<String?>(null)
        private set
    var keptTwice by mutableStateOf<List<KeptTwice>>(emptyList())
        private set
    val revision: Pair<Long, Int> get() = pulled to changed

    fun start(open: () -> Notes, link: (Notes) -> Unit) {
        if (notes != null || starting) {
            return
        }
        starting = true
        problem = null
        scope.launch {
            when (val opened = withContext(worker) { load { open().also { openedOnWorker = it } } }) {
                is Loaded.Failed -> problem = opened.message
                is Loaded.Ready -> {
                    notes = opened.value
                    wake = WakeWatch(opened.value.wakeFd) { readNews(opened.value) }
                    changed++
                    editors.saveAll()
                    relink(link)
                }
            }
            starting = false
        }
    }

    fun relink(link: (Notes) -> Unit) {
        val opened = notes ?: return
        scope.launch {
            val linked = withContext(worker) { load { link(opened) } }
            syncProblem = (linked as? Loaded.Failed)?.message
            readNews(opened)
        }
    }

    suspend fun <T> read(ask: (Notes) -> T): Loaded<T>? {
        val opened = notes ?: return null
        return withContext(worker) { load { ask(opened) } }
    }

    val editors = NoteEditors { path ->
        NoteEditor(
            path,
            scope,
            read = { editor -> read { it.read(editor.path).text } },
            write = { editor, base, text -> read { if (editor.isGone) SavedNote(text, "") else it.save(editor.path, base, text) } },
            onSaved = { changed++ },
        )
    }

    suspend fun change(act: (Notes) -> Unit): String? {
        val done = read(act)
        changed++
        return (done as? Loaded.Failed)?.message
    }

    suspend fun rename(path: String, isFolder: Boolean, name: String): String? =
        relocate(path, childPath(parentOf(path), if (isFolder) name else "$name.md"), isFolder) { it.rename(path, name) }

    suspend fun move(path: String, isFolder: Boolean, destination: String): String? =
        relocate(path, childPath(destination, path.substringAfterLast('/')), isFolder) { it.move(path, destination) }

    suspend fun delete(path: String): String? = change {
        it.delete(path)
        editors.follow(path, null)
    }

    private suspend fun relocate(from: String, to: String, isFolder: Boolean, act: (Notes) -> Unit): String? = change {
        try {
            act(it)
        } finally {
            if (it.holds(to, isFolder) && !it.holds(from, isFolder)) {
                editors.follow(from, to)
            }
        }
    }

    fun syncNow() {
        notes?.sync()
    }

    fun keepHeldDeletes() {
        notes?.keepHeldDeletes()
    }

    fun approveHeldDeletes() {
        notes?.approveHeldDeletes()
    }

    fun forgetCopies() {
        keptTwice = emptyList()
    }

    fun shutDown() {
        scope.cancel()
        wake?.close()
        wake = null
        notes = null
        executor.execute { openedOnWorker?.close() }
        executor.shutdown()
    }

    private fun readNews(from: Notes) {
        val news = from.news()
        sync = news.sync
        pulled = news.revision
        keptTwice = keptTwice + news.keptTwice
    }
}
