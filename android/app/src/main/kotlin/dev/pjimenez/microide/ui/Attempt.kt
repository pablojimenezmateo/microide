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
