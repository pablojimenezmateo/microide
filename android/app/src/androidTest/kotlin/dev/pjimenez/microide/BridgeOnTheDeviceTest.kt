package dev.pjimenez.microide

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.BridgeError
import dev.pjimenez.microide.bridge.Endpoint
import dev.pjimenez.microide.bridge.Host
import dev.pjimenez.microide.bridge.KeyKind
import dev.pjimenez.microide.bridge.KeystoreKeys
import java.io.File
import java.security.KeyStore
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class BridgeOnTheDeviceTest {
    private val keystoreName = "microide-test.background"
    private val otherName = "microide-test.other"
    private lateinit var root: File
    private lateinit var bridge: Bridge

    @Before
    fun freshBridge() {
        root = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "bridge-test").apply {
            deleteRecursively()
            mkdirs()
        }
        bridge = Bridge(File(root, "files").apply { mkdirs() }, File(root, "no-backup").apply { mkdirs() })
    }

    @After
    fun forgetTheTestKeys() {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        listOf(keystoreName, otherName).forEach { store.deleteEntry(it) }
        root.deleteRecursively()
    }

    private fun makeBackgroundKey() {
        bridge.createKey(KeyKind.Background, KeystoreKeys.create(keystoreName))
    }

    @Test
    fun theKeyIsMadeOnTheDeviceAndSavedOnlyWrappedByTheKeystore() {
        makeBackgroundKey()
        val saved = bridge.savedKeys()[KeyKind.Background]
        assertTrue(saved!!.publicKey.startsWith("ssh-ed25519 "))
        assertEquals(keystoreName, saved.keystoreKey)
        val file = File(root, "no-backup/keys/background.key").readBytes()
        assertFalse("the file holds no plaintext key", String(file, Charsets.ISO_8859_1).contains("OPENSSH PRIVATE KEY"))
    }

    @Test
    fun theWrappedKeyUnwrapsInTheBridgeAndReachesTheNetwork() {
        makeBackgroundKey()
        val id = bridge.putHost(Host(name = "nowhere", target = Endpoint("127.0.0.1", 9, "nobody")))
        val check = runBlocking { bridge.checkKey(id, KeyKind.Background, KeystoreKeys.usable(keystoreName)!!) }
        assertEquals("the key unwrapped and the link was tried: ${check.message}", "unreachable", check.outcome)
    }

    @Test
    fun aKeyTheKeystoreCannotUnwrapIsReportedAsLocked() {
        makeBackgroundKey()
        val id = bridge.putHost(Host(name = "nowhere", target = Endpoint("127.0.0.1", 9, "nobody")))
        val other = KeystoreKeys.create(otherName)
        val error = runCatching { runBlocking { bridge.checkKey(id, KeyKind.Background, other) } }.exceptionOrNull()
        assertTrue("a key wrapped by another keystore key does not open: $error", error is BridgeError && error.message == "The key is locked")
    }

    @Test
    fun aForgottenKeyIsNotMade() {
        makeBackgroundKey()
        bridge.forgetSavedKey(KeyKind.Background)
        assertEquals(null, bridge.savedKeys()[KeyKind.Background])
    }

    @Test
    fun aNameWithAnEmojiComesBackAsItWasTyped() {
        val name = "desk 🌱 Büro 日本"
        bridge.putHost(Host(name = name, target = Endpoint("127.0.0.1", 9, "nobody")))
        assertEquals(name, bridge.hosts().single().name)
        val saved = File(root, "files/hosts").readBytes()
        assertTrue("the file holds plain UTF-8", String(saved, Charsets.UTF_8).contains(name))
    }
}
