package dev.pjimenez.microide.ui

import kotlin.coroutines.CoroutineContext
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.filterNotNull
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.withContext

class OnceOpen<T : Any>(private val worker: CoroutineContext) {
    private val opening = MutableStateFlow<Loaded<T>?>(null)

    val opened: T? get() = (opening.value as? Loaded.Ready)?.value

    fun begin() {
        opening.value = null
    }

    fun end(result: Loaded<T>) {
        opening.value = result
    }

    suspend fun <R> ask(question: (T) -> R): Loaded<R> =
        when (val result = opening.filterNotNull().first()) {
            is Loaded.Failed -> result
            is Loaded.Ready -> withContext(worker) { load { question(result.value) } }
        }
}
