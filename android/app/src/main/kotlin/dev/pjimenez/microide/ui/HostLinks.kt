package dev.pjimenez.microide.ui

import android.os.Looper
import android.os.MessageQueue
import android.os.ParcelFileDescriptor
import androidx.compose.runtime.mutableStateMapOf
import dev.pjimenez.microide.bridge.HostLink
import dev.pjimenez.microide.bridge.LinkStatus

class HostLinks {
    private class Watched(val link: HostLink, val wake: ParcelFileDescriptor)

    private val links = HashMap<String, Watched>()
    private val statuses = mutableStateMapOf<String, LinkStatus>()
    private val queue: MessageQueue get() = Looper.getMainLooper().queue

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
        val wake = ParcelFileDescriptor.fromFd(link.wakeFd)
        links[id] = Watched(link, wake)
        statuses[id] = link.status()
        queue.addOnFileDescriptorEventListener(wake.fileDescriptor, MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT) { _, _ ->
            statuses[id] = link.status()
            MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT
        }
    }

    fun close(id: String) {
        val watched = links.remove(id) ?: return
        statuses.remove(id)
        queue.removeOnFileDescriptorEventListener(watched.wake.fileDescriptor)
        watched.wake.close()
        Thread(watched.link::close, "link-close").start()
    }

    fun closeAll() = links.keys.toList().forEach(::close)
}
