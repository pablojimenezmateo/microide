package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.NotesStatus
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
    private var editing: NoteEditor? = null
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

    fun editor(path: String): NoteEditor =
        editing?.takeIf { it.path == path } ?: NoteEditor(
            path,
            scope,
            read = { read { it.read(path).text } },
            write = { base, text -> read { it.save(path, base, text) } },
            onSaved = { changed++ },
        ).also { editing = it }

    suspend fun change(act: (Notes) -> Unit): String? {
        val done = read(act)
        changed++
        return (done as? Loaded.Failed)?.message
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
