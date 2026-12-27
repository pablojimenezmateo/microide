package dev.pjimenez.microide.ui

import androidx.compose.runtime.mutableStateMapOf
import dev.pjimenez.microide.bridge.HostLink
import dev.pjimenez.microide.bridge.LinkStatus

class HostLinks {
    private class Watched(val link: HostLink, val wake: WakeWatch)

    private val links = HashMap<String, Watched>()
    private val statuses = mutableStateMapOf<String, LinkStatus>()

    fun status(id: String): LinkStatus? = statuses[id]

    fun isOpen(id: String): Boolean = id in links

    fun link(id: String): HostLink? = links[id]?.link

    fun connect(id: String) {
        links[id]?.link?.connect()
    }

    fun stop(id: String) {
        links[id]?.link?.stop()
    }

    fun adopt(id: String, link: HostLink) {
        close(id)
        links[id] = Watched(link, WakeWatch(link.wakeFd) { statuses[id] = link.status() })
        statuses[id] = link.status()
    }

    fun close(id: String) {
        val watched = links.remove(id) ?: return
        statuses.remove(id)
        watched.wake.close()
        discard(watched.link)
    }

    fun discard(link: HostLink) {
        Thread(link::close, "link-close").start()
    }

    fun closeAll() = links.keys.toList().forEach(::close)
}
