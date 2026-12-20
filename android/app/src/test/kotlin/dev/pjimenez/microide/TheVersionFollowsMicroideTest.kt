package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Test

class TheVersionFollowsMicroideTest {
    private val desktop = Regex("""project\(microide VERSION (\d+)\.(\d+)\.(\d+)""")
        .find(File("../../CMakeLists.txt").readText())!!.destructured.toList().map(String::toInt)

    @Test
    fun theNameIsTheDesktopVersion() {
        assertEquals(desktop.joinToString("."), BuildConfig.VERSION_NAME)
    }

    @Test
    fun theCodeGrowsWithEveryRelease() {
        val (major, minor, patch) = desktop
        assertEquals(major * 10_000 + minor * 100 + patch, BuildConfig.VERSION_CODE)
    }
}
