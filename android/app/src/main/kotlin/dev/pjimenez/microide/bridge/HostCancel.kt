package dev.pjimenez.microide.bridge

import java.util.concurrent.atomic.AtomicBoolean
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

interface HostCancel {
    val handle: Long

    fun cancel()

    fun close()
}

class NativeCancel : HostCancel {
    override val handle = NativeBridge.cancelNew()

    override fun cancel() = NativeBridge.cancel(handle)

    override fun close() = NativeBridge.cancelFree(handle)
}

suspend fun <T> untilLeft(cancel: HostCancel = NativeCancel(), ask: (cancel: Long) -> T): T =
    try {
        withContext(Dispatchers.IO) {
            val answered = AtomicBoolean(false)
            val leaving = launch(start = CoroutineStart.UNDISPATCHED) {
                try {
                    awaitCancellation()
                } finally {
                    if (!answered.get()) cancel.cancel()
                }
            }
            try {
                ask(cancel.handle)
            } finally {
                answered.set(true)
                leaving.cancel()
            }
        }
    } finally {
        cancel.close()
    }
