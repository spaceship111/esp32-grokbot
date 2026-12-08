package dev.pocketgrok.app.net

import android.content.Context

/**
 * Holds the scoped device token (DEVICE_TOKENS["<badge id>"] on the Worker). Never logged, never built in.
 * TODO(phase 2): wrap with an Android Keystore AES key (EncryptedSharedPreferences is deprecated).
 */
class TokenStore(ctx: Context) {
    private val prefs = ctx.getSharedPreferences("pocket_auth", Context.MODE_PRIVATE)
    var token: String?
        get() = prefs.getString("device_token", null)
        set(v) { prefs.edit().putString("device_token", v).apply() }
    var deviceId: String
        get() = prefs.getString("device_id", "pocket-001")!!
        set(v) { prefs.edit().putString("device_id", v).apply() }

    /** Accepts the PWA-style pairing fragment: …#token=XXXX (fragment is never sent to a server). */
    fun enrollFromFragment(fragment: String): Boolean {
        val t = fragment.removePrefix("#").split('&').firstOrNull { it.startsWith("token=") }?.removePrefix("token=")
        if (t == null || t.length < 16) return false
        token = t; return true
    }
}
