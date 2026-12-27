package dev.pjimenez.microide.sync

import android.app.job.JobInfo
import android.app.job.JobScheduler
import android.content.ComponentName
import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import androidx.compose.runtime.mutableStateOf
import androidx.core.content.edit
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.SavedKey
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

enum class ScheduleStep { Schedule, Cancel, Leave }

fun periodicSyncIsWanted(settingOn: Boolean, hosts: List<Host>, keys: Map<KeyKind, SavedKey?>): Boolean =
    settingOn && hosts.any { it.notesHub } && keys[KeyKind.Background] != null

fun scheduleStep(wanted: Boolean, scheduled: Boolean): ScheduleStep =
    when {
        wanted == scheduled -> ScheduleStep.Leave
        wanted -> ScheduleStep.Schedule
        else -> ScheduleStep.Cancel
    }

fun countsAsWifi(overWifi: Boolean, metered: Boolean): Boolean = overWifi && !metered

object PeriodicSync {
    const val JOB_ID = 1
    const val PERIOD_MILLIS = 60 * 60 * 1000L

    private const val FILE = "notes"
    private const val PERIODIC_SYNC = "periodic_sync"
    private val on = mutableStateOf<Boolean?>(null)
    private val inOrder = Dispatchers.IO.limitedParallelism(1)
    val scope = CoroutineScope(SupervisorJob() + inOrder)

    fun isOn(context: Context): Boolean =
        on.value ?: context.getSharedPreferences(FILE, Context.MODE_PRIVATE).getBoolean(PERIODIC_SYNC, true).also { on.value = it }

    fun setOn(context: Context, wanted: Boolean) {
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit { putBoolean(PERIODIC_SYNC, wanted) }
        on.value = wanted
        if (!wanted) {
            scope.launch { apply(context, wanted = false) }
        }
    }

    suspend fun reconcile(context: Context, bridge: Bridge): Boolean = withContext(inOrder) {
        try {
            periodicSyncIsWanted(isOn(context), bridge.hosts(), bridge.savedKeys()).also { apply(context, it) }
        } catch (_: BridgeError) {
            false
        }
    }

    fun apply(context: Context, wanted: Boolean) {
        val scheduler = context.getSystemService(JobScheduler::class.java)
        when (scheduleStep(wanted, scheduler.getPendingJob(JOB_ID) != null)) {
            ScheduleStep.Schedule -> scheduler.schedule(
                JobInfo.Builder(JOB_ID, ComponentName(context, NotesSyncJob::class.java))
                    .setPeriodic(PERIOD_MILLIS)
                    .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
                    .setPersisted(true)
                    .build(),
            )
            ScheduleStep.Cancel -> scheduler.cancel(JOB_ID)
            ScheduleStep.Leave -> Unit
        }
    }

    fun onWifi(context: Context, network: Network?): Boolean {
        val capabilities = context.getSystemService(ConnectivityManager::class.java).getNetworkCapabilities(network) ?: return false
        return countsAsWifi(
            overWifi = capabilities.hasTransport(NetworkCapabilities.TRANSPORT_WIFI),
            metered = !capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED),
        )
    }
}
