package com.vclient.app.ui.theme

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// ────────────────────────── Palette ──────────────────────────

object VColors {
    val Background = Color(0xFF0B0E17)
    val Surface = Color(0xFF141A28)
    val SurfaceHigh = Color(0xFF1B2236)
    val Border = Color(0xFF232C45)

    val Primary = Color(0xFF8866FF)
    val PrimaryDim = Color(0xFF5B45C9)
    val Secondary = Color(0xFF4FE3C1)
    val Danger = Color(0xFFFF6B6B)
    val Warning = Color(0xFFFFC857)

    val TextPrimary = Color(0xFFEFF2FA)
    val TextSecondary = Color(0xFF9AA3B8)
    val TextFaint = Color(0xFF5E6880)

    val gradient = Brush.linearGradient(listOf(Primary, Color(0xFFB08CFF), Secondary))
    val playGradient = Brush.linearGradient(listOf(Color(0xFF7B5CFF), Color(0xFF4FE3C1)))
}

private val DarkScheme = darkColorScheme(
    primary = VColors.Primary,
    onPrimary = Color.White,
    secondary = VColors.Secondary,
    onSecondary = Color(0xFF06231C),
    background = VColors.Background,
    onBackground = VColors.TextPrimary,
    surface = VColors.Surface,
    onSurface = VColors.TextPrimary,
    surfaceVariant = VColors.SurfaceHigh,
    onSurfaceVariant = VColors.TextSecondary,
    outline = VColors.Border,
    error = VColors.Danger,
    onError = Color.White,
)

private val VTypography = Typography(
    displaySmall = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Black,
        fontSize = 34.sp,
        letterSpacing = (-0.5).sp,
    ),
    headlineMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Bold,
        fontSize = 24.sp,
    ),
    titleLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 18.sp,
    ),
    titleMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 15.sp,
    ),
    bodyLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Normal,
        fontSize = 15.sp,
        lineHeight = 22.sp,
    ),
    bodyMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Normal,
        fontSize = 13.5.sp,
        lineHeight = 20.sp,
    ),
    labelLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Bold,
        fontSize = 14.sp,
        letterSpacing = 0.6.sp,
    ),
    labelMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 12.sp,
        letterSpacing = 0.4.sp,
    ),
)

private val VShapes = Shapes(
    extraLarge = RoundedCornerShape(24.dp),
    large = RoundedCornerShape(20.dp),
    medium = RoundedCornerShape(14.dp),
    small = RoundedCornerShape(10.dp),
)

@Composable
fun VClientTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = DarkScheme,
        typography = VTypography,
        shapes = VShapes,
        content = content,
    )
}
