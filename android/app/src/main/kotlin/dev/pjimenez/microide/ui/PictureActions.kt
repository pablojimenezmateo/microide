package dev.pjimenez.microide.ui

import android.content.ActivityNotFoundException
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts.PickVisualMedia
import androidx.activity.result.contract.ActivityResultContracts.TakePicture
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.core.content.FileProvider
import dev.pjimenez.microide.ui.theme.TextAction
import java.io.File
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter
import java.util.Locale
import kotlinx.coroutines.launch

fun photoName(at: LocalDateTime): String = "photo-${DateTimeFormatter.ofPattern("yyyy-MM-dd-HHmmss", Locale.ROOT).format(at)}.jpg"

@Composable
fun PictureActions(notes: NotesPlace, editor: NoteEditor) {
    val context = LocalContext.current.applicationContext
    val scope = rememberCoroutineScope()
    var taking by rememberSaveable { mutableStateOf<String?>(null) }

    fun attach(picture: Uri, after: () -> Unit = {}) {
        scope.launch {
            when (val link = notes.read { it.attachPicture(context, editor.path, picture) }) {
                null -> editor.report("The notes are not open yet.")
                is Loaded.Failed -> editor.report(link.message)
                is Loaded.Ready -> editor.insert(link.value)
            }
            after()
        }
    }

    val pick = rememberLauncherForActivityResult(PickVisualMedia()) { picture -> picture?.let { attach(it) } }
    val take = rememberLauncherForActivityResult(TakePicture()) { isTaken ->
        val photo = taking?.let { File(it) }
        taking = null
        if (isTaken && photo != null) {
            attach(FileProvider.getUriForFile(context, "${context.packageName}.pictures", photo)) { photo.delete() }
        } else {
            photo?.delete()
        }
    }
    TextAction("Picture") { pick.launch(PickVisualMediaRequest(PickVisualMedia.ImageOnly)) }
    TextAction("Camera") {
        val photo = File(picturesFolder(context), photoName(LocalDateTime.now()))
        taking = photo.path
        try {
            take.launch(FileProvider.getUriForFile(context, "${context.packageName}.pictures", photo))
        } catch (_: ActivityNotFoundException) {
            taking = null
            editor.report("There is no camera app on this phone.")
        }
    }
}
