package dev.pjimenez.microide

import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.util.LogPrinter
import org.junit.runner.notification.Failure
import org.junit.runner.notification.RunListener

class MainThreadOnFailure : RunListener() {
    override fun testFailure(failure: Failure) {
        val looper = Looper.getMainLooper()
        val main = looper.thread
        looper.dump(LogPrinter(Log.ERROR, TAG), "${failure.description.displayName}: main queue ")
        repeat(SAMPLES) { sample ->
            val frames = main.stackTrace.joinToString("\n") { "    at $it" }
            Log.e(TAG, "${failure.description.displayName}: main thread (${main.state}), sample ${sample + 1} of $SAMPLES\n$frames")
            SystemClock.sleep(SAMPLE_INTERVAL_MS)
        }
    }

    private companion object {
        const val TAG = "MainThreadOnFailure"
        const val SAMPLES = 5
        const val SAMPLE_INTERVAL_MS = 200L
    }
}
