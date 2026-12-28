package dev.pjimenez.microide

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ScreensAskTheBridgeOffTheMainThreadTest {
    private val app = File("src/main/kotlin/dev/pjimenez/microide")
    private val sources = listOf("ui", "sync", "reminders", "MainActivity.kt").flatMap { File(app, it).walkTopDown() }.filter { it.extension == "kt" }
    private val asked = Regex("""(?<![.\w])(bridge|keys)(?:\.|::)(\w+)""")
    private val handedOn = Regex("""(?<=[(,])\s*(bridge|keys)\s*(?=[,)])""")
    private val offTheMainThread = listOf(
        Regex("""\boffScreen\s*\{$"""),
        Regex("""\bchanges\.make\(.*\)\s*\{$"""),
        Regex("""\bloadedOffScreen\s*(\([^{}]*\))?\s*\{$"""),
        Regex("""\bhandedOver\(\{$"""),
        Regex("""\bval linkNotes = \{$"""),
        Regex("""\bnotes\.start\(\{$"""),
        Regex("""\b(open|link) = \{$"""),
        Regex("""\bwithContext\((Dispatchers\.IO|inOrder)\)\s*\{$"""),
    )
    private val suspends = app.walkTopDown().filter { it.extension == "kt" }
        .flatMap { file -> Regex("""\bsuspend fun (?:<[^>]+> )?(\w+)""").findAll(file.readText()).map { it.groupValues[1] } }
        .toSet()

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

    private fun calledWith(source: String, argument: Int): String {
        var open = 0
        for (index in argument - 1 downTo 0) {
            when (source[index]) {
                ')' -> open++
                '(' -> if (open-- == 0) return source.substring(0, index).takeLastWhile { it.isLetterOrDigit() || it == '_' }
            }
        }
        return ""
    }

    private fun askedOnTheMainThread(source: String): List<String> {
        val calls = asked.findAll(source).map { Triple(it.range.first, it.groupValues[2], it.value) }
        val handed = handedOn.findAll(source)
            .map { argument -> argument to calledWith(source, argument.range.first) }
            .filter { (_, called) -> called.firstOrNull()?.isLowerCase() == true }
            .map { (argument, called) -> Triple(argument.range.first, called, "$called(${argument.groupValues[1]})") }
        return (calls + handed)
            .filter { (_, called) -> called !in suspends }
            .filter { (at) -> openersAround(source, at).none { opener -> offTheMainThread.any { it.containsMatchIn(opener) } } }
            .map { (_, _, shown) -> shown }
            .toList()
    }

    @Test
    fun theRuleSeesACallInCompositionAndInAClickHandler() {
        val composed = "@Composable\nfun Hosts(bridge: Bridge) {\n    val hosts = remember { load { bridge.hosts() } }\n}\n"
        val clicked = "@Composable\nfun Save(bridge: Bridge) {\n    PrimaryAction(\"Save\") {\n        attempt({ problem = it }) {\n            bridge.putHost(edited)\n        }\n    }\n}\n"
        val referenced = "@Composable\nfun Keys(keys: KeyRing) {\n    val page = remember { keysPage(keys::saved) }\n}\n"
        assertEquals(listOf("bridge.hosts", "bridge.putHost", "keys::saved"), askedOnTheMainThread(composed + clicked + referenced))
    }

    @Test
    fun theRuleSeesABridgeHandedToAFunctionThatReadsForItself() {
        val stopped = "override fun onStop() {\n    super.onStop()\n    Schedule.renew(this, bridge)\n    scope.launch { missing(first(1), keys) }\n}\n"
        assertEquals(listOf("renew(bridge)", "missing(keys)"), askedOnTheMainThread(stopped))
    }

    @Test
    fun theRuleAcceptsABridgeHandedToAScreenOrToASuspendingFunction() {
        val composed = "setContent { App(state, bridge, keys) }\nval keys = KeyRing(bridge)\nfun Hosts(bridge: Bridge, keys: KeyRing) = Unit\n"
        val suspended = "scope.launch { unlockedKey(keys, KeyKind.Terminal, unlock) }\noffScreen { renew(this, bridge) }\n"
        assertEquals(emptyList<String>(), askedOnTheMainThread(composed + suspended))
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
