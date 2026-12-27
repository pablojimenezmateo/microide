package dev.pjimenez.microide.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.produceState
import java.util.concurrent.atomic.AtomicInteger
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

object OffScreen {
    private val asked = AtomicInteger()

    val isIdle: Boolean get() = asked.get() == 0

    suspend fun <T> ask(what: () -> T): T {
        asked.incrementAndGet()
        try {
            return withContext(Dispatchers.IO) { what() }
        } finally {
            asked.decrementAndGet()
        }
    }
}

suspend fun <T> offScreen(what: () -> T): T = OffScreen.ask(what)

@Composable
fun <T> loadedOffScreen(vararg keys: Any?, what: () -> T): Loaded<T>? =
    produceState<Loaded<T>?>(null, *keys) { value = offScreen { load(what) } }.value
