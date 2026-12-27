package dev.pjimenez.microide

import org.junit.Assert.assertEquals
import org.junit.Test

class TheMachineNameIsTheDevicesNameTest {
    @Test
    fun theNameTheUserGaveTheDeviceIsUsed() {
        assertEquals("Ana's phone", deviceNameFrom("Ana's phone", "Pixel 8"))
    }

    @Test
    fun aDeviceWithoutANameIsCalledByItsModel() {
        assertEquals("Pixel 8", deviceNameFrom(null, "Pixel 8"))
        assertEquals("Pixel 8", deviceNameFrom("", "Pixel 8"))
        assertEquals("Pixel 8", deviceNameFrom("   ", "Pixel 8"))
    }
}
