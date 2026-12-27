package dev.pjimenez.microide.ui.theme

import androidx.compose.material3.Typography
import androidx.compose.runtime.Composable
import androidx.compose.runtime.ReadOnlyComposable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

const val UI_FONT_ASSET = "JetBrainsMono-Regular.ttf"

data class TypeScale(
    val heading1: TextStyle,
    val heading2: TextStyle,
    val body: TextStyle,
    val caption: TextStyle,
    val small: TextStyle,
) {
    val roles: List<TextStyle> get() = listOf(heading1, heading2, body, caption, small)
}

fun typeScale(family: FontFamily): TypeScale {
    val stock = Typography().bodyLarge
    fun role(size: Int, line: Int, tracking: Double) =
        stock.copy(fontFamily = family, fontWeight = FontWeight.Normal, fontSize = size.sp, lineHeight = line.sp, letterSpacing = tracking.sp)
    return TypeScale(
        heading1 = role(24, 32, 0.0),
        heading2 = role(20, 28, 0.0),
        body = role(16, 24, 0.5),
        caption = role(14, 20, 0.25),
        small = role(12, 16, 0.4),
    )
}

fun TypeScale.asTypography(): Typography =
    Typography(
        displayLarge = heading1,
        displayMedium = heading1,
        displaySmall = heading1,
        headlineLarge = heading1,
        headlineMedium = heading1,
        headlineSmall = heading1,
        titleLarge = heading2,
        titleMedium = body,
        titleSmall = caption,
        bodyLarge = body,
        bodyMedium = caption,
        bodySmall = small,
        labelLarge = caption,
        labelMedium = small,
        labelSmall = small,
    )

val LocalTypeScale = staticCompositionLocalOf { typeScale(FontFamily.Monospace) }

object Type {
    val Heading1: TextStyle
        @Composable @ReadOnlyComposable get() = LocalTypeScale.current.heading1
    val Heading2: TextStyle
        @Composable @ReadOnlyComposable get() = LocalTypeScale.current.heading2
    val Body: TextStyle
        @Composable @ReadOnlyComposable get() = LocalTypeScale.current.body
    val Caption: TextStyle
        @Composable @ReadOnlyComposable get() = LocalTypeScale.current.caption
    val Small: TextStyle
        @Composable @ReadOnlyComposable get() = LocalTypeScale.current.small
}
