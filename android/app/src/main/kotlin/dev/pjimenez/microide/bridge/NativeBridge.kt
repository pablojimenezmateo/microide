package dev.pjimenez.microide.bridge

import javax.crypto.SecretKey

object NativeBridge {
    init {
        System.loadLibrary("microide_mobile")
    }

    @JvmStatic external fun hostsList(hostsPath: String): String

    @JvmStatic external fun hostsPut(hostsPath: String, host: String): String

    @JvmStatic external fun hostsRemove(hostsPath: String, id: String): String

    @JvmStatic external fun hostsPin(hostsPath: String, id: String, hop: String, fingerprint: String): String

    @JvmStatic external fun hostsForgetKey(hostsPath: String, id: String, hop: String): String

    @JvmStatic external fun keysCreate(keysDir: String, kind: String, keystoreName: String, keystoreKey: SecretKey): String

    @JvmStatic external fun keysRewrap(
        keysDir: String,
        kind: String,
        oldKey: SecretKey,
        newKeystoreName: String,
        newKey: SecretKey,
    ): String

    @JvmStatic external fun keysForget(keysDir: String, kind: String): String

    @JvmStatic external fun keysList(keysDir: String): String

    @JvmStatic external fun authorizedKeys(keysDir: String, deviceName: String): String

    @JvmStatic external fun jumpAuthorizedKeys(hostsPath: String, keysDir: String, id: String, deviceName: String): String

    @JvmStatic external fun linkOpen(hostsPath: String, keysDir: String, id: String, key: SecretKey, handle: LongArray): String

    @JvmStatic external fun linkConnect(handle: Long)

    @JvmStatic external fun linkStop(handle: Long)

    @JvmStatic external fun linkClose(handle: Long)

    @JvmStatic external fun linkWakeFd(handle: Long): Int

    @JvmStatic external fun linkStatus(handle: Long): String

    @JvmStatic external fun linkTerminals(handle: Long, cancel: Long): String

    @JvmStatic external fun linkFolders(handle: Long, cancel: Long): String

    @JvmStatic external fun keyCheck(hostsPath: String, keysDir: String, id: String, kind: String, key: SecretKey, cancel: Long): String
    @JvmStatic external fun cancelNew(): Long
    @JvmStatic external fun cancel(handle: Long)
    @JvmStatic external fun cancelFree(handle: Long)

    @JvmStatic external fun notesOpen(filesDir: String, deviceName: String, handle: LongArray): String

    @JvmStatic external fun notesLink(handle: Long, hostsPath: String, keysDir: String, key: SecretKey): String

    @JvmStatic external fun notesClose(handle: Long)

    @JvmStatic external fun notesWakeFd(handle: Long): Int

    @JvmStatic external fun notesStatus(handle: Long): String

    @JvmStatic external fun notesSync(handle: Long)

    @JvmStatic external fun notesUnlink(handle: Long)
    @JvmStatic external fun notesSyncUnder(handle: Long, inBackground: Boolean, onWifi: Boolean)

    @JvmStatic external fun notesKeepHeldDeletes(handle: Long)

    @JvmStatic external fun notesApproveHeldDeletes(handle: Long)

    @JvmStatic external fun notesList(handle: Long, folder: String): String

    @JvmStatic external fun notesFolders(handle: Long): String

    @JvmStatic external fun notesFind(handle: Long, query: String): String

    @JvmStatic external fun notesCreate(handle: Long, folder: String, name: String): String

    @JvmStatic external fun notesCreateFolder(handle: Long, parent: String, name: String): String

    @JvmStatic external fun notesRename(handle: Long, path: String, newName: String): String

    @JvmStatic external fun notesMove(handle: Long, path: String, destination: String): String

    @JvmStatic external fun notesDelete(handle: Long, path: String): String

    @JvmStatic external fun notesDeleted(handle: Long): String

    @JvmStatic external fun notesRestore(handle: Long, id: String): String

    @JvmStatic external fun notesRead(handle: Long, path: String): String

    @JvmStatic external fun notesAttach(handle: Long, note: String, source: String, name: String): String

    @JvmStatic external fun notesAppend(handle: Long, path: String, text: String): String

    @JvmStatic external fun notesSave(handle: Long, path: String, base: String, text: String): String
    @JvmStatic external fun notesWasSaved(handle: Long, path: String, base: String, text: String): Boolean

    @JvmStatic external fun notesToggleTask(handle: Long, path: String, line: Int, shown: String): String

    @JvmStatic external fun reminderChoices(): String

    @JvmStatic external fun reminderPreview(note: String, typed: String, now: Long): String

    @JvmStatic external fun notesReminders(handle: Long, now: Long): String

    @JvmStatic external fun notesRemind(handle: Long, path: String, typed: String, now: Long): String

    @JvmStatic external fun notesRemoveReminder(handle: Long, path: String, now: Long): String

    @JvmStatic external fun notesSnoozeReminder(handle: Long, path: String, now: Long): String

    @JvmStatic external fun notesSeeReminder(handle: Long, path: String, now: Long): String

    @JvmStatic external fun notesRingDue(handle: Long, now: Long): String
}
