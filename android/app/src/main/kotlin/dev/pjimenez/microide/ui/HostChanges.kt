package dev.pjimenez.microide.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.async

class HostChanges(private val scope: CoroutineScope, private val closeLink: (String) -> Unit, private val relinkNotes: () -> Unit) {
    var isRunning by mutableStateOf(false)
        private set

    suspend fun make(id: String?, endsLink: Boolean, done: () -> Unit, write: () -> Unit) {
        if (isRunning) {
            return
        }
        isRunning = true
        scope.async {
            try {
                offScreen(write)
                relinkNotes()
                if (endsLink && id != null) {
                    closeLink(id)
                }
                done()
            } finally {
                isRunning = false
            }
        }.await()
    }
}
