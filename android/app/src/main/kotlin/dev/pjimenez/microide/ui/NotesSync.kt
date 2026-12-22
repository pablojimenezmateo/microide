package dev.pjimenez.microide.ui

import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dev.pjimenez.microide.bridge.KeptTwice
import dev.pjimenez.microide.bridge.NotesLink
import dev.pjimenez.microide.bridge.NotesStatus
import java.util.concurrent.Executors

class NotesSync {
    private class Watched(val link: NotesLink, val wake: WakeWatch)

    private val worker = Executors.newSingleThreadExecutor { Thread(it, "notes-link") }
    private val main = Handler(Looper.getMainLooper())
    private var watched: Watched? = null
    private var attempts = 0

    var opening by mutableStateOf(false)
        private set
    var status by mutableStateOf<NotesStatus?>(null)
        private set
    var problem by mutableStateOf<String?>(null)
        private set
    var keptTwice by mutableStateOf<List<KeptTwice>>(emptyList())
        private set

    fun open(connect: () -> NotesLink) {
        if (watched != null || opening) {
            return
        }
        opening = true
        problem = null
        val attempt = ++attempts
        worker.execute {
            val opened = load(connect)
            main.post { finish(attempt, opened) }
        }
    }

    fun restart(connect: () -> NotesLink) {
        close()
        open(connect)
    }

    fun sync() {
        watched?.link?.sync()
    }

    fun keepHeldDeletes() {
        watched?.link?.keepHeldDeletes()
    }

    fun approveHeldDeletes() {
        watched?.link?.approveHeldDeletes()
    }

    fun forgetCopies() {
        keptTwice = emptyList()
    }

    fun shutDown() {
        close()
        worker.shutdown()
    }

    private fun close() {
        attempts++
        opening = false
        status = null
        problem = null
        val closing = watched ?: return
        watched = null
        closing.wake.close()
        worker.execute(closing.link::close)
    }

    private fun finish(attempt: Int, opened: Loaded<NotesLink>) {
        if (attempt != attempts) {
            if (opened is Loaded.Ready) {
                Thread(opened.value::close, "notes-link-close").start()
            }
            return
        }
        opening = false
        when (opened) {
            is Loaded.Failed -> problem = opened.message
            is Loaded.Ready -> {
                watched = Watched(opened.value, WakeWatch(opened.value.wakeFd) { read(opened.value) })
                read(opened.value)
            }
        }
    }

    private fun read(link: NotesLink) {
        val now = link.status()
        status = now
        keptTwice = keptTwice + now.keptTwice
    }
}
