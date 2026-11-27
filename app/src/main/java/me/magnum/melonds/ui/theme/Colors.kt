package me.magnum.melonds.ui.theme

import androidx.compose.material.darkColors
import androidx.compose.material.lightColors
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.colorResource
import me.magnum.melonds.R

val uncheckedThumbColor: Color @Composable get() = colorResource(id = R.color.switchThumbUnselected)
val gameMasteryColor: Color get() = Color(0xFFFFD700)

val LightMelonColors @Composable get() = lightColors(
    primary = Color(0xFF97204F),
    primaryVariant = Color(0xFF73133C),
    secondary = Color(0xFFA61D59),
    secondaryVariant = Color(0xFF73133C),
    background = Color(0xFFFFF8F2),
    surface = Color(0xFFFFF8F2),
    onPrimary = Color.White,
    onSecondary = Color.White,
    onSurface = Color(0xFF32182A),
    onBackground = Color(0xFF32182A),
)

val DarkMelonColors @Composable get() = darkColors(
    primary = Color(0xFF392238),
    primaryVariant = Color(0xFF241624),
    secondary = Color(0xFFFF87B4),
    secondaryVariant = Color(0xFFFF87B4),
    background = Color(0xFF2A1D2A),
    surface = Color(0xFF2A1D2A),
    onPrimary = Color.White,
    onSecondary = Color(0xFF341329),
    onSurface = Color(0xFFFFF1F6),
    onBackground = Color(0xFFFFF1F6),
)
