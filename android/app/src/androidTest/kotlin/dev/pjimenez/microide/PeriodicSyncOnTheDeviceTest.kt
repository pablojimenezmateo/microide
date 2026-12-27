package dev.pjimenez.microide

import android.app.job.JobInfo
import android.app.job.JobScheduler
import android.content.Context
import android.net.NetworkCapabilities
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.sync.NotesSyncJob
import dev.pjimenez.microide.sync.PeriodicSync
import kotlinx.coroutines.job
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class PeriodicSyncOnTheDeviceTest {
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext
    private val scheduler = context.getSystemService(JobScheduler::class.java)

    @After
    fun leaveNothingScheduled() {
        PeriodicSync.setOn(context, false)
        awaitWhatIsLeftToDo()
        PeriodicSync.setOn(context, true)
    }

    private fun awaitWhatIsLeftToDo() = runBlocking { PeriodicSync.scope.coroutineContext.job.children.forEach { it.join() } }

    @Test
    fun theJobIsHourlyOnAnyNetworkAndSurvivesAReboot() {
        PeriodicSync.apply(context, wanted = true)
        val job = scheduler.getPendingJob(PeriodicSync.JOB_ID)
        assertNotNull("the periodic sync is scheduled", job)
        job!!
        assertEquals(NotesSyncJob::class.java.name, job.service.className)
        assertTrue(job.isPeriodic)
        assertEquals(60 * 60 * 1000L, job.intervalMillis)
        assertTrue(job.isPersisted)
        val network = job.requiredNetwork
        assertNotNull("it runs only with a network", network)
        assertTrue(network!!.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET))
        assertFalse("and on any network, metered or not", network.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED))
        assertFalse(job.isRequireCharging)
        assertFalse(job.isRequireDeviceIdle)
    }

    @Test
    fun aSecondAskLeavesTheScheduledJobAsItIs() {
        PeriodicSync.apply(context, wanted = true)
        PeriodicSync.apply(context, wanted = true)
        assertEquals(1, scheduler.allPendingJobs.count { it.id == PeriodicSync.JOB_ID })
    }

    @Test
    fun switchingTheSettingOffLeavesNoScheduledJob() {
        assertTrue("the setting is on by default", PeriodicSync.isOn(context))
        PeriodicSync.apply(context, wanted = true)
        PeriodicSync.setOn(context, false)
        awaitWhatIsLeftToDo()
        assertNull(scheduler.getPendingJob(PeriodicSync.JOB_ID))
        assertFalse(PeriodicSync.isOn(context))
    }
}
