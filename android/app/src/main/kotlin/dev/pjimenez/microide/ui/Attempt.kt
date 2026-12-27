package dev.pjimenez.microide.ui

import dev.pjimenez.microide.bridge.BridgeError
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.cancellation.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext

fun Throwable.shown(): String = if (this is BridgeError) message.orEmpty() else (message ?: javaClass.simpleName)

inline fun <T> attempt(failed: (String) -> T, block: () -> T): T =
    try {
        block()
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (error: Exception) {
        failed(error.shown())
    }

sealed interface Loaded<out T> {
    data class Ready<T>(val value: T) : Loaded<T>

    data class Failed(val message: String) : Loaded<Nothing>
}

inline fun <T> load(block: () -> T): Loaded<T> = attempt({ Loaded.Failed(it) }) { Loaded.Ready(block()) }

suspend fun <T> handedOver(open: () -> T, drop: (T) -> Unit): T {
    val opened = AtomicReference<Loaded.Ready<T>?>(null)
    try {
        return withContext(Dispatchers.IO + NonCancellable) { open().also { opened.set(Loaded.Ready(it)) } }
            .also { currentCoroutineContext().ensureActive() }
    } catch (left: CancellationException) {
        opened.get()?.let { drop(it.value) }
        throw left
    }
}
