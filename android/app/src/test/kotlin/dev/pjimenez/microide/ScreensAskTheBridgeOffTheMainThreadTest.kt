package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreensAskTheBridgeOffTheMainThreadTest {
    private val app = File("src/main/kotlin/dev/pjimenez/microide")
    private val sources = File(app, "ui").walkTopDown().filter { it.extension == "kt" }.toList() + File(app, "MainActivity.kt")
    private val asked = Regex("""(?<![.\w])(bridge|keys)(?:\.|::)(\w+)""")
    private val offTheMainThread = listOf(
        Regex("""\boffScreen\s*\{$"""),
        Regex("""\bchanges\.make\(.*\)\s*\{$"""),
        Regex("""\bloadedOffScreen\s*(\([^{}]*\))?\s*\{$"""),
        Regex("""\bhandedOver\(\{$"""),
        Regex("""\bval linkNotes = \{$"""),
        Regex("""\bnotes\.start\(\{$"""),
    )
    private val suspendsOnItsOwn = setOf("checkKey")

    private fun openersAround(source: String, at: Int): List<String> {
        val open = ArrayList<Int>()
        for (index in 0 until at) {
            when (source[index]) {
                '{' -> open += index
                '}' -> open.removeLastOrNull()
            }
        }
        return open.map { brace -> source.substring(source.lastIndexOf('\n', brace) + 1, brace + 1) }
    }

    private fun askedOnTheMainThread(source: String): List<String> =
        asked.findAll(source)
            .filter { it.groupValues[2] !in suspendsOnItsOwn }
            .filter { call -> openersAround(source, call.range.first).none { opener -> offTheMainThread.any { it.containsMatchIn(opener) } } }
            .map { it.value }
            .toList()

    @Test
    fun theRuleSeesACallInCompositionAndInAClickHandler() {
        val composed = "@Composable\nfun Hosts(bridge: Bridge) {\n    val hosts = remember { load { bridge.hosts() } }\n}\n"
        val clicked = "@Composable\nfun Save(bridge: Bridge) {\n    PrimaryAction(\"Save\") {\n        attempt({ problem = it }) {\n            bridge.putHost(edited)\n        }\n    }\n}\n"
        val referenced = "@Composable\nfun Keys(keys: KeyRing) {\n    val page = remember { keysPage(keys::saved) }\n}\n"
        assertEquals(listOf("bridge.hosts", "bridge.putHost", "keys::saved"), askedOnTheMainThread(composed + clicked + referenced))
    }

    @Test
    fun theRuleAcceptsACallMadeOffTheMainThread() {
        val loaded = "@Composable\nfun Hosts(bridge: Bridge) {\n    val hosts = loadedOffScreen(generation) { bridge.hosts() }\n    val keys = loadedOffScreen { keys.missing() }\n}\n"
        val clicked = "fun save() {\n    scope.launch {\n        offScreen { bridge.putHost(edited) }\n        links.adopt(id, handedOver({ bridge.openLink(id, key) }, links::discard))\n        bridge.checkKey(id, kind, key)\n    }\n}\n"
        val other = "fun closeAll() = links.keys.toList().forEach(::close)\n"
        assertEquals(emptyList<String>(), askedOnTheMainThread(loaded + clicked + other))
    }

    @Test
    fun theScreensAreFound() {
        assertTrue("the app's screens are where this test looks", sources.size >= 20)
        assertTrue("and they ask the bridge", sources.sumOf { asked.findAll(it.readText()).count() } >= 15)
    }

    @Test
    fun noScreenReadsOrWritesAFileWhileItComposesOrHandlesATap() {
        val found = sources.flatMap { file -> askedOnTheMainThread(file.readText()).map { "${file.name}: $it" } }
        assertEquals("a bridge or key ring call runs in offScreen { } or loadedOffScreen { }", emptyList<String>(), found)
    }
}
