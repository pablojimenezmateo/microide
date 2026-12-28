package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.NotesState
import dev.pjimenez.microide.bridge.NotesStatus
import dev.pjimenez.microide.bridge.SavedNote
import dev.pjimenez.microide.bridge.SyncConditions
import dev.pjimenez.microide.bridge.childPath
import dev.pjimenez.microide.bridge.holds
import dev.pjimenez.microide.bridge.parentOf
import dev.pjimenez.microide.bridge.secondsNow
import java.util.concurrent.Executors
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.async
import kotlinx.coroutines.cancel
import kotlinx.coroutines.joinAll
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class NotesPlace(private val onGone: (String) -> Unit = {}) {
    private val executor = Executors.newSingleThreadExecutor { Thread(it, "notes") }
    private val worker = executor.asCoroutineDispatcher()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private var openedOnWorker: Notes? = null
    private val opening = OnceOpen<Notes>(worker)
    private val notes: Notes? get() = opening.opened
    private var wake: WakeWatch? = null
    private var starting = false
    private var closed = false
    @Volatile private var conditions = SyncConditions(inBackground = false, onWifi = false)
    private var backgroundSync: BackgroundSync? = null
    private var link: ((Notes) -> Unit)? = null
    @Volatile private var attend: (Notes) -> Unit = {}
    private var pulled by mutableLongStateOf(0)
    private var changed by mutableIntStateOf(0)

    var sync by mutableStateOf<NotesStatus?>(null)
        private set
    var syncProblem by mutableStateOf<String?>(null)
        private set
    var keptTwice by mutableStateOf<List<KeptTwice>>(emptyList())
        private set
    val revision: Pair<Long, Int> get() = pulled to changed
    var isShown = false
        private set
    @Volatile var holdsLink = false
        private set

    companion object {
        var open: NotesPlace? = null
            private set
    }

    fun start(open: () -> Notes, link: (Notes) -> Unit, attend: (Notes) -> Unit) {
        this.link = link
        this.attend = attend
        if (notes != null || starting) {
            return
        }
        Companion.open?.takeIf { it !== this }?.shutDown()
        Companion.open = this
        starting = true
        opening.begin()
        scope.launch {
            val opened = withContext(worker) {
                load { open().also { openedOnWorker = it }.also { it.syncUnder(conditions) }.also(::attendTo) }
            }
            opening.end(opened)
            when (opened) {
                is Loaded.Failed -> endBackgroundSync()
                is Loaded.Ready -> {
                    wake = WakeWatch(opened.value.wakeFd) { readNews(opened.value) }
                    changed++
                    editors.saveAll()
                    relink()
                }
            }
            starting = false
        }
    }

    fun relink() {
        val opened = notes ?: return
        val linking = link ?: return
        holdsLink = true
        scope.launch {
            val linked = withContext(worker) { load { linking(opened) } }
            syncProblem = (linked as? Loaded.Failed)?.message
            if (!isShown && backgroundSync == null) {
                backgroundSync = BackgroundSync {}
            }
            backgroundSync?.linked = true
            readNews(opened)
        }
    }

    fun show() {
        isShown = true
        endBackgroundSync()
        syncUnder(SyncConditions(inBackground = false, onWifi = false))
        attendReminders()
        if (linkStep(isShown, holdsLink, syncIsOver = false) == LinkStep.Relink) {
            relink()
        }
    }

    fun hide(onWifi: Boolean) {
        isShown = false
        syncUnder(SyncConditions(inBackground = true, onWifi))
        val opened = notes ?: return
        val saves = editors.saveAll()
        backgroundSync = BackgroundSync {}.also { it.linked = true }
        scope.launch {
            saves.joinAll()
            readNews(opened)
        }
    }

    fun syncInBackground(onWifi: Boolean, open: () -> Notes, link: (Notes) -> Unit, attend: (Notes) -> Unit, done: () -> Unit) {
        backgroundSync = BackgroundSync(done)
        syncUnder(SyncConditions(inBackground = true, onWifi))
        this.link = link
        if (notes == null) start(open, link, attend) else relink()
    }

    fun stopBackgroundSync() {
        backgroundSync = null
        dropWhenHidden(syncIsOver = true)
    }

    private fun dropWhenHidden(syncIsOver: Boolean) {
        val opened = notes ?: return
        if (linkStep(isShown, holdsLink, syncIsOver) == LinkStep.Drop) {
            holdsLink = false
            executor.execute { opened.unlink() }
        }
    }

    private fun syncUnder(next: SyncConditions) {
        conditions = next
        val opened = notes ?: return
        executor.execute { opened.syncUnder(next) }
    }

    private fun endBackgroundSync() {
        backgroundSync?.also { backgroundSync = null }?.done?.invoke()
        dropWhenHidden(syncIsOver = true)
    }

    suspend fun <T> read(ask: (Notes) -> T): Loaded<T> = opening.ask(ask)

    val editors = NoteEditors { path ->
        NoteEditor(
            path,
            scope,
            read = { editor -> read { it.read(editor.path).text } },
            write = { editor, base, text -> read { if (editor.isGone) SavedNote(text, "") else it.save(editor.path, base, text) } },
            wasSaved = { editor, kept -> read { it.wasSaved(editor.path, kept.base, kept.text) } },
            onSaved = { changed++ },
        )
    }

    suspend fun change(act: (Notes) -> Unit): String? = scope.async { changed(act) }.await()

    private suspend fun changed(act: (Notes) -> Unit): String? {
        val done = read {
            try {
                act(it)
            } finally {
                attendTo(it)
            }
        }
        changed++
        return (done as? Loaded.Failed)?.message
    }

    private fun attendTo(opened: Notes) {
        load { attend(opened) }
    }

    fun attendReminders() {
        val opened = notes ?: return
        executor.execute { attendTo(opened) }
    }

    fun seen(path: String) {
        scope.launch {
            read {
                it.seeReminder(path, secondsNow())
                attendTo(it)
            }
        }
    }

    private suspend fun takeAway(path: String, act: (Notes) -> Unit): String? = scope.async {
        changed(act).also { if (it == null) onGone(path) }
    }.await()

    suspend fun rename(path: String, isFolder: Boolean, name: String): String? =
        relocate(path, childPath(parentOf(path), if (isFolder) name else "$name.md"), isFolder) { it.rename(path, name) }

    suspend fun move(path: String, isFolder: Boolean, destination: String): String? =
        relocate(path, childPath(destination, path.substringAfterLast('/')), isFolder) { it.move(path, destination) }

    suspend fun delete(path: String): String? = takeAway(path) {
        it.delete(path)
        editors.follow(path, null)
    }

    private suspend fun relocate(from: String, to: String, isFolder: Boolean, act: (Notes) -> Unit): String? = takeAway(from) {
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
        if (closed) {
            return
        }
        closed = true
        if (Companion.open === this) {
            Companion.open = null
        }
        endBackgroundSync()
        scope.cancel()
        wake?.close()
        wake = null
        opening.begin()
        executor.execute { openedOnWorker?.close() }
        executor.shutdown()
    }

    private fun readNews(from: Notes) {
        val news = from.news()
        sync = news.sync
        if (pulled != news.revision) {
            pulled = news.revision
            attendReminders()
        }
        keptTwice = keptTwice + news.keptTwice
        endBackgroundSyncOnceAttended()
    }

    private fun endBackgroundSyncOnceAttended() {
        val ending = backgroundSync?.takeIf { it.isOver(syncProblem, sync) } ?: return
        val attended = pulled
        scope.launch {
            withContext(worker) {}
            if (backgroundSync === ending && pulled == attended && ending.isOver(syncProblem, sync)) {
                endBackgroundSync()
            }
        }
    }
}

enum class LinkStep { Keep, Drop, Relink }

fun linkStep(shown: Boolean, linked: Boolean, syncIsOver: Boolean): LinkStep =
    when {
        shown && !linked -> LinkStep.Relink
        !shown && linked && syncIsOver -> LinkStep.Drop
        else -> LinkStep.Keep
    }

class BackgroundSync(val done: () -> Unit) {
    var linked = false

    fun isOver(problem: String?, status: NotesStatus?): Boolean =
        linked && (problem != null || status == null || status.state != NotesState.Syncing)
}
