package dev.pjimenez.microide

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.ParcelFileDescriptor
import androidx.core.content.FileProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.BlockKind
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.Notes
import dev.pjimenez.microide.bridge.QUICK_NOTE
import dev.pjimenez.microide.ui.Shared
import dev.pjimenez.microide.ui.addShared
import dev.pjimenez.microide.ui.picturesFolder
import dev.pjimenez.microide.ui.sharedFrom
import java.io.File
import java.io.IOException
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

private const val PICTURES = "content://media/external/images/media"
private const val OTHER_PICTURE = "/sdcard/Pictures/microide-other-app.png"

@RunWith(AndroidJUnit4::class)
class SharedPicturesOnTheDeviceTest {
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext
    private val picture = File(picturesFolder(context), "my photo.png")
    private lateinit var root: File
    private lateinit var notes: Notes

    @Before
    fun openNotes() {
        root = File(context.cacheDir, "shared-test").apply {
            deleteRecursively()
            mkdirs()
        }
        picture.writeBytes(byteArrayOf(1, 2, 3))
        notes = Bridge(root, File(root, "no-backup").apply { mkdirs() }).openNotes("Test phone")
    }

    @After
    fun closeNotes() {
        notes.close()
        root.deleteRecursively()
        picture.delete()
        shell("rm -f $OTHER_PICTURE")
    }

    private fun shell(command: String): String {
        val output = InstrumentationRegistry.getInstrumentation().uiAutomation.executeShellCommand(command)
        return ParcelFileDescriptor.AutoCloseInputStream(output).use { it.readBytes().decodeToString() }
    }

    private fun pictureOfAnotherApp(): Uri {
        shell("screencap -p $OTHER_PICTURE")
        val name = File(OTHER_PICTURE).name
        val row = shell("content query --uri $PICTURES --projection _id --where _display_name='$name'")
        val id = checkNotNull(Regex("_id=(\\d+)").find(row)) { "the picture is not listed: $row" }.groupValues[1]
        return Uri.parse("$PICTURES/$id")
    }

    private fun address(file: File): Uri = FileProvider.getUriForFile(context, "${context.packageName}.pictures", file)

    @Test
    fun aSharedPictureIsStoredUnderItsNameAndShownInTheNote() {
        notes.addShared(context, QUICK_NOTE, Shared("a view", listOf(address(picture), address(picture))))
        val images = notes.read(QUICK_NOTE).blocks.filter { it.kind == BlockKind.Image }.map { File(it.image) }
        assertEquals(2, images.toSet().size)
        assertEquals("my photo.png", images.first().name)
        images.forEach { assertArrayEquals(byteArrayOf(1, 2, 3), it.readBytes()) }
        assertEquals("no copy is left behind", listOf(picture), picturesFolder(context).listFiles().orEmpty().toList())
    }

    @Test
    fun aPictureThatIsGoneOrRefusedSaysSoAndChangesNoNote() {
        val gone = address(File(picturesFolder(context), "gone.png"))
        val refused = pictureOfAnotherApp()
        for ((address, message) in listOf(
            gone to "The picture is not there any more.",
            refused to "The other app gave no access to the picture.",
        )) {
            val error = assertThrows(IOException::class.java) { notes.addShared(context, QUICK_NOTE, Shared("", listOf(address))) }
            assertEquals(message, error.message)
        }
        assertEquals(emptyList<String>(), notes.list("").notes.map { it.name })
    }

    @Test
    fun aShareNamesOnlyContentAddresses() {
        val share = Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(
            Intent.EXTRA_STREAM,
            arrayListOf(address(picture), Uri.fromFile(File(root, "notes.md"))),
        )
        assertEquals(listOf(address(picture)), sharedFrom(share)?.pictures)
        assertNull(sharedFrom(Intent(Intent.ACTION_MAIN)))
        assertNull(sharedFrom(Intent(Intent.ACTION_SEND)))
    }
}
