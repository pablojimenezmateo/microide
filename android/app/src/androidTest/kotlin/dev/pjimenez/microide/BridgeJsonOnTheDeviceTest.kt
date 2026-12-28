package dev.pjimenez.microide

import androidx.test.ext.junit.runners.AndroidJUnit4
import dev.pjimenez.microide.bridge.answer
import dev.pjimenez.microide.bridge.hostFrom
import dev.pjimenez.microide.bridge.hostTerminalFrom
import dev.pjimenez.microide.bridge.hostTerminalsFrom
import dev.pjimenez.microide.bridge.keyCheckFrom
import dev.pjimenez.microide.bridge.noteRemindersFrom
import dev.pjimenez.microide.bridge.notesNewsFrom
import dev.pjimenez.microide.bridge.notesSyncFrom
import dev.pjimenez.microide.bridge.reminderChoicesFrom
import dev.pjimenez.microide.bridge.reminderRoundFrom
import dev.pjimenez.microide.bridge.savedKeysFrom
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class BridgeJsonOnTheDeviceTest {
    private val keyCheck = """{"outcome":"ready","ready":true,"message":"","protocol":7,"release":"3.1.0","host_key":null}"""
    private val refusal =
        """{"hop":"target","pinned":"","offered":"ssh-ed25519 SHA256:x","offered_file":"/etc/ssh/ssh_host_ed25519_key.pub"}"""
    private val terminal = """{"handle":1,"root":"/","cwd":"/srv","clients":1,"exited":false}"""
    private val host = """{"id":"h","name":"n","address":"a","port":22,"user":"u","pinned_key":"","notes_hub":false,"commands":[],"jump":null}"""

    private val notes =
        """{"state":"synced","hub":"desk","reason":"","waiting":0,"held_deletes":0,"blocked":[{"path":"a.md","reason":"r"}],""" +
            """"trash_error":"","unkept_versions":0,"unkept_version_error":"","unreadable":0,"first_unreadable":"",""" +
            """"refused_hub_paths":0,"first_refused_hub_path":"","state_set_aside":"","other_hub_set_aside":"","changes_refused":""}"""

    private fun without(json: String, key: String) = JSONObject(json).apply { remove(key) }

    private fun assertEveryFieldIsRequired(json: String, decode: (JSONObject) -> Any?) {
        decode(JSONObject(json))
        for (key in JSONObject(json).keys()) {
            assertThrows("without $key", JSONException::class.java) { decode(without(json, key)) }
        }
    }

    @Test
    fun aKeyCheckWithoutAnyOfItsFieldsIsAnError() {
        assertEveryFieldIsRequired(keyCheck) { keyCheckFrom(it) }
        val check = keyCheckFrom(JSONObject(keyCheck))
        assertEquals(7, check.protocol)
        assertNull(check.hostKey)
    }

    @Test
    fun aHostKeyRefusalWithoutAnyOfItsFieldsIsAnError() {
        val checked = { hostKey: JSONObject -> keyCheckFrom(JSONObject(keyCheck).put("host_key", hostKey)) }
        assertEveryFieldIsRequired(refusal) { checked(it) }
        assertEquals("/etc/ssh/ssh_host_ed25519_key.pub", checked(JSONObject(refusal)).hostKey?.offeredFile)
    }

    @Test
    fun aHostWithoutAnyOfItsFieldsIsAnError() {
        assertEveryFieldIsRequired(host) { hostFrom(it) }
        assertNull(hostFrom(JSONObject(host)).jump)
    }

    @Test
    fun aTerminalRowNeedsEveryFieldTheServerAlwaysWritesAndNamesNoCommandWhenItWritesNone() {
        assertEveryFieldIsRequired(terminal) { hostTerminalFrom(it) }
        assertEquals("", hostTerminalFrom(JSONObject(terminal)).command)
        assertEquals("vim", hostTerminalFrom(JSONObject(terminal).put("command", "vim")).command)
        assertEveryFieldIsRequired("""{"terminals":[$terminal],"complete":true}""") { hostTerminalsFrom(it) }
    }

    @Test
    fun theKeyListNamesBothKindsEvenWhenNoneIsSaved() {
        assertEveryFieldIsRequired("""{"terminal":null,"background":null}""") { savedKeysFrom(it) }
    }

    @Test
    fun anAnswerSaysWhetherItIsOkAndARefusalSaysWhy() {
        assertThrows(JSONException::class.java) { answer("{}") }
        assertThrows(JSONException::class.java) { answer("""{"ok":false}""") }
    }

    @Test
    fun aReminderWithoutAnyOfItsFieldsIsAnError() {
        val round = """{"unseen":[{"note":"a.md","title":"Reminder: a","line":"","rings":true}],"next_due":0}"""
        assertEveryFieldIsRequired(round) { reminderRoundFrom(it) }
        assertNull("no reminder is pending", reminderRoundFrom(JSONObject(round)).nextDue)
        assertEveryFieldIsRequired("""{"note":"a.md","title":"Reminder: a","line":"","rings":true}""") {
            reminderRoundFrom(JSONObject(round).put("unseen", JSONArray().put(it)))
        }
        assertEveryFieldIsRequired("""{"note":"a.md","label":"14:30","unseen":false}""") {
            noteRemindersFrom(JSONObject().put("reminders", JSONArray().put(it)))
        }
        assertEveryFieldIsRequired("""{"label":"Remind in 1 Hour","when":"1h"}""") {
            reminderChoicesFrom(JSONObject().put("choices", JSONArray().put(it)))
        }
    }

    @Test
    fun aNotesStatusWithoutAnyOfItsFieldsIsAnError() {
        assertEveryFieldIsRequired(notes) { notesSyncFrom(it) }
        assertEquals("r", notesSyncFrom(JSONObject(notes)).blocked.single().reason)
        val news = """{"sync":null,"kept_twice":[{"path":"a.md","copy":"b.md"}],"revision":3}"""
        assertEveryFieldIsRequired(news) { notesNewsFrom(it) }
        assertNull(notesNewsFrom(JSONObject(news)).sync)
        assertEquals("b.md", notesNewsFrom(JSONObject(news)).keptTwice.single().copy)
    }
}
