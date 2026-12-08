package dev.pocketgrok.app.tts

import android.content.Context
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import dev.pocketgrok.app.audio.Pcm
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import java.io.File
import java.util.Locale
import java.util.UUID

/** Produces 16 kHz mono PCM for the badge speaker. */
interface TtsEngine {
    suspend fun synthesize(text: String, lang: String?): ShortArray?
    /** Fire-and-forget play on the phone speaker. */
    fun speak(text: String, lang: String?)
    fun close()
}

/** Android TextToSpeech (Google/Samsung engine) → WAV file → 16 kHz PCM. */
class AndroidTts(private val ctx: Context) : TtsEngine {
    private val ready = CompletableDeferred<Boolean>()
    private val tts = TextToSpeech(ctx) { ready.complete(it == TextToSpeech.SUCCESS) }

    override suspend fun synthesize(text: String, lang: String?): ShortArray? {
        if (withTimeoutOrNull(5_000) { ready.await() } != true) return null
        // Only languages whose voice is already installed on the phone; otherwise null → Worker TTS fallback.
        val loc = Locale.forLanguageTag(dev.pocketgrok.app.lang.LanguageProbe.normalize(lang ?: "en"))
        if (tts.setLanguage(loc) < TextToSpeech.LANG_AVAILABLE) return null   // → Worker MeloTTS fallback
        val id = UUID.randomUUID().toString()
        val out = File(ctx.cacheDir, "tts-$id.wav")
        val done = CompletableDeferred<Boolean>()
        tts.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
            override fun onStart(u: String?) {}
            override fun onDone(u: String?) { if (u == id) done.complete(true) }
            @Deprecated("old API") override fun onError(u: String?) { if (u == id) done.complete(false) }
        })
        if (tts.synthesizeToFile(text, null, out, id) != TextToSpeech.SUCCESS) return null
        val ok = withTimeoutOrNull(20_000) { done.await() } == true
        if (!ok) return null
        val (pcm, rate) = Pcm.fromWav(out.readBytes())
        out.delete()
        return Pcm.resample(pcm, rate, Pcm.RATE)
    }

    override fun speak(text: String, lang: String?) {
        if (!ready.isCompleted) return
        val loc = Locale.forLanguageTag(dev.pocketgrok.app.lang.LanguageProbe.normalize(lang ?: "en"))
        runCatching {
            if (tts.setLanguage(loc) < TextToSpeech.LANG_AVAILABLE) return
            tts.speak(text, TextToSpeech.QUEUE_FLUSH, null, UUID.randomUUID().toString())
        }
    }

    override fun close() = tts.shutdown()
}

