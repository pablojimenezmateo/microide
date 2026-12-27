package dev.pjimenez.microide.bridge

class CountedHandle(private val handle: Long, private val close: (Long) -> Unit) {
    private var users = 0
    private var ended = false
    private var closed = false

    fun hold(): Long? = synchronized(this) {
        if (ended) null else handle.also { users++ }
    }

    fun letGo() {
        if (synchronized(this) { users--; isLastUse() }) close(handle)
    }

    fun end() {
        if (synchronized(this) { ended = true; isLastUse() }) close(handle)
    }

    inline fun <T> use(gone: () -> T, call: (Long) -> T): T {
        val held = hold() ?: return gone()
        try {
            return call(held)
        } finally {
            letGo()
        }
    }

    private fun isLastUse(): Boolean = (ended && users == 0 && !closed).also { if (it) closed = true }
}
