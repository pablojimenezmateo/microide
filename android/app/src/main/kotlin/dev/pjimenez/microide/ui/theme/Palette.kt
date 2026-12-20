package dev.pjimenez.microide.ui.theme

import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import kotlin.math.roundToInt

data class Palette(
    val windowBackground: Color,
    val chromeBackground: Color,
    val chromeText: Color,
    val chromeTextSecondary: Color,
    val surfaceBackground: Color,
    val surfaceRaised: Color,
    val border: Color,
    val accent: Color,
    val textPrimary: Color,
    val textSecondary: Color,
    val textMuted: Color,
    val textDisabled: Color,
    val rowHighlight: Color,
    val selectionFill: Color,
    val diagnosticError: Color,
    val diagnosticWarning: Color,
    val diagnosticInfo: Color,
    val diagnosticHint: Color,
) {
    val primaryPressed: Color get() = blend(accent, textPrimary, 0.18f)

    fun tone(tone: Tone): Color =
        when (tone) {
            Tone.Default -> textPrimary
            Tone.Muted -> textMuted
            Tone.Accent -> accent
            Tone.Info -> diagnosticInfo
            Tone.Warning -> diagnosticWarning
            Tone.Error -> diagnosticError
            Tone.Ready -> diagnosticHint
        }
}

enum class Tone { Default, Muted, Accent, Info, Warning, Error, Ready }

private fun blend(base: Color, tint: Color, amount: Float): Color {
    fun channel(a: Float, b: Float): Float = ((a * (1 - amount) + b * amount) * 255).roundToInt() / 255f
    return Color(channel(base.red, tint.red), channel(base.green, tint.green), channel(base.blue, tint.blue), channel(base.alpha, tint.alpha))
}

val LocalPalette = staticCompositionLocalOf { darkPalette }

val LocalTerminalColors = staticCompositionLocalOf { darkTerminalColors }
