package dev.pjimenez.microide

import android.os.Bundle
import android.os.Parcel
import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.ui.MAX_KEPT_CHARACTERS
import dev.pjimenez.microide.ui.UnsavedText
import dev.pjimenez.microide.ui.toBundle
import dev.pjimenez.microide.ui.unsavedTexts
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

private const val SAFE_STATE_BYTES = 200_000

@RunWith(AndroidJUnit4::class)
class UnsavedNotesOnTheDeviceTest {
    @Test
    fun theLongestKeptTextFitsWhatAndroidKeepsAndComesBackWhole() {
        val texts = listOf(UnsavedText("n.md", "ä".repeat(MAX_KEPT_CHARACTERS / 2), "ö".repeat(MAX_KEPT_CHARACTERS / 2 - 4)))
        val parcel = Parcel.obtain()
        try {
            parcel.writeBundle(texts.toBundle())
            assertTrue("the state takes ${parcel.dataSize()} bytes", parcel.dataSize() < SAFE_STATE_BYTES)
            parcel.setDataPosition(0)
            assertEquals(texts, parcel.readBundle(Bundle::class.java.classLoader)?.unsavedTexts())
        } finally {
            parcel.recycle()
        }
    }
}
