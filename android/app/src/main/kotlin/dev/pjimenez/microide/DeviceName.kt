package dev.pjimenez.microide

import android.content.Context
import android.os.Build
import android.provider.Settings

fun deviceNameFrom(named: String?, model: String): String = named?.trim()?.takeIf { it.isNotEmpty() } ?: model

fun deviceName(context: Context): String =
    deviceNameFrom(Settings.Global.getString(context.contentResolver, Settings.Global.DEVICE_NAME), Build.MODEL)
