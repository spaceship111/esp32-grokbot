package dev.pocketgrok.app.lang

import java.util.Locale

/** Where speech-to-text for one language runs. */
enum class Route { ON_DEVICE, CLOUD }

/**
 * Per-language STT routing, rebuilt from [LanguageProbe] on every app start / resume.
 * A language runs on the phone only when the phone reports an installed offline model for it
 * (exact tag first, then same language); anything else goes to the cloud fallback, i.e. the
 * Worker's existing POST /v1/utterance (DESIGN.md §6, WorkerApi.postUtterance).
 *
 * Named SttLangRouter because stt.SttRouter (the engine chain) already exists; that class consults
 * [current] to skip local engines for CLOUD languages.
 */
class SttLangRouter(private val sttOnDevice: Boolean, installed: List<String>) {
    constructor(l: InstalledLanguages) : this(l.sttOnDevice, l.sttInstalled)

    private val installed: List<String> = if (sttOnDevice) installed.filter { it.isNotBlank() } else emptyList()

    fun route(langTag: String?): Route = when {
        installed.isEmpty() -> Route.CLOUD
        langTag.isNullOrBlank() -> Route.ON_DEVICE           // no hint: recognizer's default (an installed model)
        else -> if (onDeviceTag(langTag) != null) Route.ON_DEVICE else Route.CLOUD
    }

    /** The installed model tag to request for [langTag], or null when it must go to the cloud. */
    fun onDeviceTag(langTag: String?): String? {
        if (installed.isEmpty() || langTag.isNullOrBlank()) return null
        val want = LanguageProbe.normalize(langTag.trim())
        installed.firstOrNull { it.equals(langTag.trim(), true) || it.equals(want, true) }?.let { return it }
        val wl = lang(want)
        if (wl.isEmpty()) return null
        val wc = Locale.forLanguageTag(want).country
        if (wc.isNotEmpty()) {
            installed.firstOrNull { lang(it) == wl && Locale.forLanguageTag(it).country.equals(wc, true) }?.let { return it }
        }
        return installed.firstOrNull { lang(it) == wl }
    }

    fun table(tags: List<String> = SHOWN): List<Pair<String, Route>> = tags.map { it to route(it) }

    companion object {
        /** TTS-capable / common languages shown on the home screen. */
        val SHOWN = listOf("en-US", "zh-CN", "cmn-Hans-CN", "zh-TW", "yue-HK", "ja-JP")

        /** Latest table for this process; null until the first probe (then local is tried, cloud on failure). */
        @Volatile var current: SttLangRouter? = null

        /** Mandarin is reported as either zh-* or cmn-*; treat them as one language. Cantonese (yue) stays separate. */
        private fun lang(tag: String): String =
            Locale.forLanguageTag(tag).language.lowercase().let { if (it == "cmn") "zh" else it }
    }
}
