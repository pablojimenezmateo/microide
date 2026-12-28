package dev.pjimenez.microide.ui

import android.content.Context
import android.os.Bundle
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.SavedStateHandle
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import dev.pjimenez.microide.bridge.TerminalNative
import dev.pjimenez.microide.ui.terminal.RetainedTerminal
import kotlinx.coroutines.launch

enum class Ending { No, Asked, Refused }

private const val UNSAVED_NOTES = "unsaved-notes"
private const val PLACES = "places"

class AppState(private val saved: SavedStateHandle = SavedStateHandle()) : ViewModel() {
    private var stack: List<Screen> by mutableStateOf(placesFrom(saved.get<ArrayList<String>>(PLACES)))
    var ending: Ending by mutableStateOf(Ending.No)
        private set
    private val terminals = HashMap<Screen, RetainedTerminal>()
    val links = HostLinks()
    val notes = NotesPlace(::leave)
    val hostChanges = HostChanges(viewModelScope, links::close, notes::relink)

    init {
        saved.get<Bundle>(UNSAVED_NOTES)?.let { notes.editors.restore(it.unsavedTexts()) }
        saved.setSavedStateProvider(UNSAVED_NOTES) { notes.editors.unsaved().toBundle() }
    }

    var shared by mutableStateOf<Shared?>(null)
        private set
    var isAddingShared by mutableStateOf(false)
        private set
    var sharedProblem by mutableStateOf<String?>(null)
        private set

    val awaitsShared: Boolean get() = shared == null && Screen.ShareTo in stack

    val screen: Screen get() = stack.last()
    val canGoBack: Boolean get() = stack.size > 1

    fun open(next: Screen) = moveTo(stack + next)

    fun back() {
        if (canGoBack) moveTo(stack.dropLast(1))
    }

    fun openNote(path: String) = Screen.Note(path).let { note -> moveTo(stack.filter { it != note } + note) }

    fun share(incoming: Shared) {
        shared = incoming
        sharedProblem = null
        moveTo(stack.filter { it != Screen.ShareTo } + Screen.ShareTo)
    }

    fun sharedInto(note: String) {
        shared = null
        moveTo(stack.map { if (it == Screen.ShareTo) Screen.Note(note) else it })
    }

    fun addShared(context: Context, note: String) {
        val adding = shared ?: return
        if (isAddingShared) {
            return
        }
        isAddingShared = true
        viewModelScope.launch {
            sharedProblem = notes.change { it.addShared(context, note, adding) }
            isAddingShared = false
            if (sharedProblem == null && shared === adding) {
                sharedInto(note)
            }
        }
    }

    fun leave(path: String) = moveTo(stack.filterNot { it.isWithinNotes(path) })

    fun leave(screen: Screen) = moveTo(stack - screen)

    fun leaveHost(id: String) = moveTo(stack.filterNot { it.isOfHost(id) })

    fun replace(next: Screen) = moveTo(stack.dropLast(1) + next)

    fun askToEnd() {
        ending = Ending.Asked
    }

    fun keepTerminal() {
        ending = Ending.No
    }

    fun endTerminal() {
        val ended = terminals[screen]?.let { TerminalNative.end(it.handle) } ?: false
        if (ended) back() else ending = Ending.Refused
    }

    private fun moveTo(next: List<Screen>) {
        stack = next
        saved[PLACES] = next.kept()
        ending = Ending.No
        for (owner in terminals.keys.filter { it !in next }) {
            terminals.remove(owner)?.end()
        }
    }

    fun terminal(owner: Screen, open: () -> Long): RetainedTerminal? =
        terminals[owner] ?: open().takeIf { it != 0L }?.let { handle -> RetainedTerminal(handle).also { terminals[owner] = it } }

    override fun onCleared() {
        links.closeAll()
        notes.shutDown()
        terminals.values.forEach { it.end() }
        terminals.clear()
    }
}
