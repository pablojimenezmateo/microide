package dev.pjimenez.microide.sync

import android.app.job.JobParameters
import android.app.job.JobService
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.deviceName
import dev.pjimenez.microide.reminders.attendReminders
import dev.pjimenez.microide.ui.NotesPlace
import kotlinx.coroutines.Job
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.launch

class NotesSyncJob : JobService() {
    private val bridge by lazy { Bridge(filesDir, noBackupFilesDir) }
    private val scope = MainScope()
    private var starting: Job? = null
    private var own: NotesPlace? = null
    private var borrowed: NotesPlace? = null

    override fun onStartJob(params: JobParameters): Boolean {
        starting = scope.launch {
            if (PeriodicSync.reconcile(this@NotesSyncJob, bridge) && NotesPlace.open?.isShown != true) {
                sync(params)
            } else {
                jobFinished(params, false)
            }
        }
        return true
    }

    private fun sync(params: JobParameters) {
        val shared = NotesPlace.open
        val place = shared ?: NotesPlace().also { own = it }
        borrowed = shared
        val keys = KeyRing(bridge)
        val device = deviceName(this)
        place.syncInBackground(
            PeriodicSync.onWifi(this, params.network),
            open = { bridge.openNotes(device) },
            link = { notes: Notes -> bridge.linkNotes(notes, keys.keystoreKey(KeyKind.Background)) },
            attend = { notes: Notes -> attendReminders(applicationContext, notes) },
        ) {
            release()
            jobFinished(params, false)
        }
    }

    override fun onStopJob(params: JobParameters): Boolean {
        starting?.cancel()
        borrowed?.stopBackgroundSync()
        release()
        return false
    }

    private fun release() {
        borrowed = null
        own?.also { own = null }?.shutDown()
    }
}
