package dev.pjimenez.microide

import android.os.Build
import android.os.Bundle
import android.provider.Settings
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
import dev.pjimenez.microide.ui.App
import dev.pjimenez.microide.ui.AppState
import dev.pjimenez.microide.ui.sharedFrom
import dev.pjimenez.microide.ui.theme.MicroideTheme
import kotlin.coroutines.resume
import kotlinx.coroutines.suspendCancellableCoroutine

class MainActivity : FragmentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(navigationBarStyle = SystemBarStyle.auto(Color.TRANSPARENT, Color.TRANSPARENT))
        window.isNavigationBarContrastEnforced = false
        super.onCreate(savedInstanceState)
        val bridge = Bridge(filesDir, noBackupFilesDir)
        val keys = KeyRing(bridge)
        val device = Settings.Global.getString(contentResolver, Settings.Global.DEVICE_NAME) ?: Build.MODEL
        val state = ViewModelProvider(this)[AppState::class.java]
        if (savedInstanceState == null) {
            takeShared(intent, state)
        }
        setContent {
            MicroideTheme {
                App(state, bridge, keys, device, ::unlock)
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        takeShared(intent, ViewModelProvider(this)[AppState::class.java])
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
