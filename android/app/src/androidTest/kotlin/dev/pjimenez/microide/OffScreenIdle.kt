package dev.pjimenez.microide

import androidx.compose.ui.test.IdlingResource
import androidx.compose.ui.test.junit4.ComposeTestRule
import dev.pjimenez.microide.ui.OffScreen

fun ComposeTestRule.awaitOffScreenWork() =
    registerIdlingResource(
        object : IdlingResource {
            override val isIdleNow: Boolean get() = OffScreen.isIdle
        },
    )
