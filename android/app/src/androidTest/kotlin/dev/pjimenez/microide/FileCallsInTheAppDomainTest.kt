package dev.pjimenez.microide

import android.system.Os
import android.system.OsConstants
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.probe.FileCalls
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class FileCallsInTheAppDomainTest {
    private lateinit var dir: File

    @Before
    fun freshDirectory() {
        val files = InstrumentationRegistry.getInstrumentation().targetContext.filesDir
        dir = File(files, "file-calls").apply {
            deleteRecursively()
            mkdirs()
        }
    }

    private fun write(name: String, text: String): File = File(dir, name).apply { writeText(text) }

    @Test
    fun theAppIsRunningInItsOwnDomain() {
        val context = File("/proc/self/attr/current").readText().trim('\u0000', '\n')
        assert(context.contains(":untrusted_app")) { "the test runs as $context" }
    }

    @Test
    fun aHardLinkIsRefusedAndTheReplaceFallsBackToTheExchange() {
        val file = write("file", "kept")
        val result = FileCalls.link(file.path, File(dir, "link").path)
        assertEquals("SELinux refuses a hard link in the app's files, so a replace takes the exchange path", OsConstants.EACCES, result)
        assertEquals("kept", file.readText())
    }

    @Test
    fun theExchangeSwapsTwoFilesInPlace() {
        val a = write("a", "first")
        val b = write("b", "second")
        val inodeOfA = Os.stat(a.path).st_ino
        assertEquals("renameat2 RENAME_EXCHANGE returns, under the app's seccomp filter and SELinux domain", 0, FileCalls.exchange(a.path, b.path))
        assertEquals("second", a.readText())
        assertEquals("first", b.readText())
        assertEquals(inodeOfA, Os.stat(b.path).st_ino)
    }

    @Test
    fun aMoveThatMustNotOverwriteIsARenameNotACopy() {
        val source = write("source", "moved")
        val taken = write("taken", "stays")
        val inode = Os.stat(source.path).st_ino
        assertEquals(OsConstants.EEXIST, FileCalls.moveNoOverwrite(source.path, taken.path))
        assertEquals("stays", taken.readText())
        val destination = File(dir, "destination")
        assertEquals(0, FileCalls.moveNoOverwrite(source.path, destination.path))
        assertEquals("renameat2 RENAME_NOREPLACE moved the file itself", inode, Os.stat(destination.path).st_ino)
    }
}
