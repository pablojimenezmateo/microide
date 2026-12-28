package dev.pjimenez.microide

import android.net.ConnectivityManager
import android.os.Bundle
import androidx.activity.compose.setContent
import androidx.biometric.BiometricManager.Authenticators
import androidx.biometric.BiometricPrompt
import android.content.Intent
import android.graphics.Color
import androidx.activity.SystemBarStyle
import androidx.activity.enableEdgeToEdge
import androidx.core.content.ContextCompat
import androidx.fragment.app.FragmentActivity
import androidx.lifecycle.ViewModelProvider
import dev.pjimenez.microide.bridge.Bridge
import dev.pjimenez.microide.bridge.KeyRing
import dev.pjimenez.microide.reminders.ACTION_OPEN_NOTE
import dev.pjimenez.microide.reminders.noteOf
import dev.pjimenez.microide.sync.PeriodicSync
import dev.pjimenez.microide.ui.App
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.sharedFrom
import dev.pjimenez.microide.ui.theme.MicroideTheme
import kotlin.coroutines.resume
import kotlinx.coroutines.launch
import kotlinx.coroutines.suspendCancellableCoroutine

class MainActivity : FragmentActivity() {
    private val bridge by lazy { Bridge(filesDir, noBackupFilesDir) }
    private val state by lazy { ViewModelProvider(this)[AppState::class.java] }

    override fun onStart() {
        super.onStart()
        state.notes.show()
    }

    override fun onStop() {
        super.onStop()
        if (isChangingConfigurations) {
            return
        }
        state.notes.hide(PeriodicSync.onWifi(this, getSystemService(ConnectivityManager::class.java).activeNetwork))
        PeriodicSync.scope.launch { PeriodicSync.reconcile(applicationContext, bridge) }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(navigationBarStyle = SystemBarStyle.auto(Color.TRANSPARENT, Color.TRANSPARENT))
        window.isNavigationBarContrastEnforced = false
        super.onCreate(savedInstanceState)
        val keys = KeyRing(bridge)
        val device = deviceName(this)
        if (savedInstanceState == null || state.awaitsShared) {
            takeShared(intent, state)
        }
        if (savedInstanceState == null) {
            openRemindedNote(intent, state)
        }
        setContent {
            MicroideTheme {
                App(state, bridge, keys, device, ::unlock)
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        takeShared(intent, state)
        openRemindedNote(intent, state)
    }

    private fun openRemindedNote(intent: Intent, state: AppState) {
        val note = noteOf(intent)?.takeIf { intent.action == ACTION_OPEN_NOTE } ?: return
        state.openNote(note)
        state.notes.seen(note)
    }

    private fun takeShared(intent: Intent, state: AppState) {
        sharedFrom(intent)?.let { state.share(it) }
    }

    private suspend fun unlock(): Boolean =
        suspendCancellableCoroutine { done ->
            val prompt = BiometricPrompt(
                this,
                ContextCompat.getMainExecutor(this),
                object : BiometricPrompt.AuthenticationCallback() {
                    override fun onAuthenticationSucceeded(result: BiometricPrompt.AuthenticationResult) {
                        done.resume(true)
                    }

                    override fun onAuthenticationError(errorCode: Int, errString: CharSequence) {
                        done.resume(false)
                    }
                },
            )
            prompt.authenticate(
                BiometricPrompt.PromptInfo.Builder()
                    .setTitle("Unlock the terminal key")
                    .setAllowedAuthenticators(Authenticators.BIOMETRIC_STRONG or Authenticators.DEVICE_CREDENTIAL)
                    .build(),
            )
        }
}
