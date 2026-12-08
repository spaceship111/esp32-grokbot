package dev.pocketgrok.app.stt

import dev.pocketgrok.app.lang.Route
import dev.pocketgrok.app.lang.SttLangRouter

data class SttResult(val text: String, val engine: String, val ms: Long, val lang: String? = null)

/** One utterance or one meeting window: feed 16 kHz mono PCM, then finish(). */
interface SttSession {
    fun feed(pcm: ShortArray, n: Int = pcm.size)
    suspend fun finish(): SttResult?   // null = engine failed / empty → router tries the next engine
    fun cancel()
}

interface SttEngine {
    val id: String
    suspend fun available(): Boolean
    fun open(langHint: String?): SttSession
}

/**
 * Local first, cloud last (DESIGN.md §6). Engines are tried in order on null/blank results.
 * Languages the phone has no installed model for (SttLangRouter.current says CLOUD) skip the local
 * engines entirely; null tells the caller to use the cloud route (/v1/utterance).
 */
class SttRouter(private val engines: List<SttEngine>) {
    suspend fun transcribe(pcm: ShortArray, langHint: String?): SttResult? {
        val routing = SttLangRouter.current
        if (routing != null && routing.route(langHint) == Route.CLOUD) return null
        val hint = routing?.onDeviceTag(langHint) ?: langHint
        for (e in engines) {
            if (!e.available()) continue
            val s = e.open(hint)
            s.feed(pcm)
            val r = runCatching { s.finish() }.getOrNull()
            if (r != null && r.text.isNotBlank()) return r
        }
        return null
    }
}
