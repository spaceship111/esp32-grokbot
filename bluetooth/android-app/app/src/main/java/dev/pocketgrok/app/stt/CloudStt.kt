package dev.pocketgrok.app.stt

import dev.pocketgrok.app.audio.Pcm
import dev.pocketgrok.app.net.WorkerApi

/**
 * Cloud fallback. The existing /v1/utterance does STT *and* forwards to the bot, so in practice the
 * BadgeLinkService calls WorkerApi.postUtterance directly instead of /v1/text when this engine is chosen.
 * A transcribe-only route (e.g. POST /v1/stt) is an optional Worker 1.6.0 addition.
 */
class CloudStt(private val api: WorkerApi) : SttEngine {
    override val id = "cloud-whisper"
    override suspend fun available() = api.hasToken()
    override fun open(langHint: String?): SttSession = object : SttSession {
        private val acc = Pcm.Accumulator()
        override fun feed(pcm: ShortArray, n: Int) = acc.add(pcm, n)
        override suspend fun finish(): SttResult? = null // TODO(phase 2): needs /v1/stt or the utterance short-circuit
        override fun cancel() = acc.reset()
    }
}
