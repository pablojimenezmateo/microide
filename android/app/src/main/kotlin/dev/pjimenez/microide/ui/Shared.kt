package dev.pjimenez.microide.ui

import android.content.ContentResolver
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import androidx.core.content.IntentCompat
import dev.pjimenez.microide.bridge.Notes
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.io.InputStream

data class Shared(val text: String, val pictures: List<Uri>)

fun sharedFrom(intent: Intent): Shared? {
    val pictures = when (intent.action) {
        Intent.ACTION_SEND -> listOfNotNull(IntentCompat.getParcelableExtra(intent, Intent.EXTRA_STREAM, Uri::class.java))
        Intent.ACTION_SEND_MULTIPLE -> IntentCompat.getParcelableArrayListExtra(intent, Intent.EXTRA_STREAM, Uri::class.java).orEmpty()
        else -> return null
    }.filter { it.scheme == ContentResolver.SCHEME_CONTENT }
    val text = sharedText(intent.getStringExtra(Intent.EXTRA_SUBJECT), intent.getCharSequenceExtra(Intent.EXTRA_TEXT)?.toString())
    return Shared(text, pictures).takeIf { text.isNotEmpty() || pictures.isNotEmpty() }
}

fun sharedText(subject: String?, text: String?): String {
    val title = subject.orEmpty().trim()
    val body = text.orEmpty().trim()
    return if (title.isEmpty() || title in body) body else "$title\n$body".trim()
}

fun picturesFolder(context: Context): File = File(context.cacheDir, "pictures").apply { mkdirs() }

fun Notes.attachPicture(context: Context, note: String, picture: Uri): String {
    val copy = File.createTempFile("incoming", null, picturesFolder(context))
    try {
        val (input, name) = openPicture(context, picture)
        input.use { from -> copy.outputStream().use { from.copyTo(it) } }
        return attach(note, copy, name)
    } finally {
        copy.delete()
    }
}

fun Notes.addShared(context: Context, note: String, shared: Shared) {
    val links = shared.pictures.map { attachPicture(context, note, it) }
    append(note, (listOf(shared.text) + links).filter { it.isNotEmpty() }.joinToString("\n\n"))
}

private fun openPicture(context: Context, picture: Uri): Pair<InputStream, String> =
    try {
        val name = pictureName(context, picture)
        (context.contentResolver.openInputStream(picture) ?: throw FileNotFoundException()) to name
    } catch (refused: SecurityException) {
        throw IOException("The other app gave no access to the picture.", refused)
    } catch (missing: FileNotFoundException) {
        throw IOException("The picture is not there any more.", missing)
    }

private fun pictureName(context: Context, picture: Uri): String {
    val named = context.contentResolver.query(picture, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
        if (it.moveToFirst()) it.getString(0) else null
    }
    return named?.takeIf { it.isNotBlank() } ?: "picture.jpg"
}
