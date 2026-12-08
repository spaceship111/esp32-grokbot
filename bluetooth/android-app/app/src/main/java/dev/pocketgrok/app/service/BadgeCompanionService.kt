package dev.pocketgrok.app.service

import android.companion.AssociationInfo
import android.companion.CompanionDeviceService
import android.os.Build
import androidx.annotation.RequiresApi

/**
 * Woken by the OS when the associated badge comes into BLE range (CDM presence observing).
 * CDM apps may start their foreground service from here even in the background.
 */
class BadgeCompanionService : CompanionDeviceService() {
    @RequiresApi(33)
    override fun onDeviceAppeared(info: AssociationInfo) {
        info.deviceMacAddress?.toString()?.uppercase()?.let { BadgeLinkService.start(this, it) }
    }

    @Deprecated("API 31-32 path")
    override fun onDeviceAppeared(address: String) {
        if (Build.VERSION.SDK_INT < 33) BadgeLinkService.start(this, address)
    }

    // Disappearing does not stop the service immediately: the badge may just be asleep. The service
    // keeps autoConnect pending; Wi-Fi fallback is decided on the badge (DESIGN.md §2.5).
}
