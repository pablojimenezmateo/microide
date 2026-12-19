package dev.pjimenez.microide.probe

object FileCalls {
    init {
        System.loadLibrary("microide_probe")
    }

    @JvmStatic external fun link(from: String, to: String): Int

    @JvmStatic external fun exchange(a: String, b: String): Int

    @JvmStatic external fun moveNoOverwrite(from: String, to: String): Int
}
