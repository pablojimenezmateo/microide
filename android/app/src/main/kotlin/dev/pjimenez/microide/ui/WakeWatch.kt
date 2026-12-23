package dev.pjimenez.microide.ui

import android.os.Looper
import android.os.MessageQueue
import android.os.ParcelFileDescriptor

class WakeWatch(fd: Int, onWake: () -> Unit) {
    private val wake = ParcelFileDescriptor.fromFd(fd)
    private val queue: MessageQueue = Looper.getMainLooper().queue

    init {
        queue.addOnFileDescriptorEventListener(wake.fileDescriptor, MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT) { _, _ ->
            onWake()
            MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT
        }
    }

    fun close() {
        queue.removeOnFileDescriptorEventListener(wake.fileDescriptor)
        wake.close()
    }
}
