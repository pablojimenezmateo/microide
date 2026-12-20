package dev.pjimenez.microide.ui

import dev.pjimenez.microide.bridge.BridgeError
import kotlin.coroutines.cancellation.CancellationException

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
