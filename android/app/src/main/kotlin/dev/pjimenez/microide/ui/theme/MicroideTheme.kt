package dev.pjimenez.microide.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.remember
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp

const val UI_FONT_ASSET = "JetBrainsMono-Regular.ttf"

private fun TextStyle.inUiFont(family: FontFamily): TextStyle = copy(fontFamily = family, fontWeight = FontWeight.Normal)

private fun uiTypography(family: FontFamily): Typography {
    val stock = Typography()
    return Typography(
        displayLarge = stock.displayLarge.inUiFont(family),
        displayMedium = stock.displayMedium.inUiFont(family),
        displaySmall = stock.displaySmall.inUiFont(family),
        headlineLarge = stock.headlineLarge.inUiFont(family),
        headlineMedium = stock.headlineMedium.inUiFont(family),
        headlineSmall = stock.headlineSmall.inUiFont(family),
        titleLarge = stock.titleLarge.inUiFont(family),
        titleMedium = stock.titleMedium.inUiFont(family),
        titleSmall = stock.titleSmall.inUiFont(family),
        bodyLarge = stock.bodyLarge.inUiFont(family),
        bodyMedium = stock.bodyMedium.inUiFont(family),
        bodySmall = stock.bodySmall.inUiFont(family),
        labelLarge = stock.labelLarge.inUiFont(family),
        labelMedium = stock.labelMedium.inUiFont(family),
        labelSmall = stock.labelSmall.inUiFont(family),
    )
}

private val square = RoundedCornerShape(0.dp)

@Composable
fun MicroideTheme(content: @Composable () -> Unit) {
    val palette = if (isSystemInDarkTheme()) darkPalette else lightPalette
    val terminalColors = if (isSystemInDarkTheme()) darkTerminalColors else lightTerminalColors
    val assets = LocalContext.current.assets
    val typography = remember(assets) { uiTypography(FontFamily(Font(UI_FONT_ASSET, assets))) }
    val base = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme()
    val scheme = base.copy(
        primary = palette.accent,
        onPrimary = palette.chromeBackground,
        secondary = palette.accent,
        onSecondary = palette.chromeBackground,
        tertiary = palette.accent,
        background = palette.windowBackground,
        onBackground = palette.textPrimary,
        surface = palette.windowBackground,
        onSurface = palette.textPrimary,
        surfaceVariant = palette.surfaceBackground,
        onSurfaceVariant = palette.textSecondary,
        surfaceContainer = palette.surfaceBackground,
        surfaceContainerHigh = palette.surfaceRaised,
        surfaceContainerHighest = palette.surfaceRaised,
        outline = palette.border,
        outlineVariant = palette.border,
        error = palette.diagnosticError,
        onError = palette.chromeBackground,
    )
    CompositionLocalProvider(LocalPalette provides palette, LocalTerminalColors provides terminalColors) {
        MaterialTheme(
            colorScheme = scheme,
            typography = typography,
            shapes = Shapes(square, square, square, square, square),
            content = content,
        )
    }
}
