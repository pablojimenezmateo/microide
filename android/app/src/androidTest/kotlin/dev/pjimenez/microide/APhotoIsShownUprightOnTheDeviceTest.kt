package dev.pjimenez.microide

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.ui.loadImage
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith

private const val START = "ffd8"
private const val TURNED_A_QUARTER = "ffe1002245786966000049492a0008000000010012010300010000000600000000000000"
private const val WIDE_PHOTO = "ffe000104a46494600010100000100010000ffdb0043000d090a0b0a080d0b0a0b0e0e0d0f13201513121213271c1e17202e2931302e292d2c333a4a3e333646372c2d405741464c4e525352323e5a615a50604a51524fffc0000b080008001001011100ffc4001500010100000000000000000000000000000708ffc40014100100000000000000000000000000000000ffda0008010100003f003053afffd9"

@RunWith(AndroidJUnit4::class)
class APhotoIsShownUprightOnTheDeviceTest {
    private fun sizeOf(hex: String): Pair<Int, Int>? {
        val file = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "photo.jpg")
        try {
            file.writeBytes(hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray())
            return loadImage(file.path)?.let { it.width to it.height }
        } finally {
            file.delete()
        }
    }

    @Test
    fun aPhotoTakenUprightIsShownUpright() {
        assertEquals(16 to 8, sizeOf(START + WIDE_PHOTO))
        assertEquals(8 to 16, sizeOf(START + TURNED_A_QUARTER + WIDE_PHOTO))
    }

    @Test
    fun whatIsNoPictureIsNotFound() = assertNull(sizeOf("00112233"))
}
