package dev.pocketgrok.app.lang

import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.speech.RecognitionSupport
import android.speech.RecognitionSupportCallback
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import android.speech.tts.TextToSpeech
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import java.util.Locale

/** What the phone already has installed. The app never downloads models; it only uses these. */
data class InstalledLanguages(
    val sttOnDevice: Boolean,
    val sttInstalled: List<String>,   // BCP-47 tags usable offline right now
    val sttSupported: List<String>,   // could be downloaded by the user in system settings
    val sttNote: String?,
    val ttsEngine: String?,
    val ttsLocal: List<String>,       // locales with at least one installed, offline voice
) {
    fun summary(): String = buildString {
        append("STT on-device: ")
        append(if (!sttOnDevice) "unavailable" else sttInstalled.ifEmpty { listOf("none installed") }.joinToString())
        sttNote?.let { append(" ($it)") }
        append("\nTTS (").append(ttsEngine ?: "no engine").append("): ")
        append(ttsLocal.ifEmpty { listOf("none installed") }.joinToString())
    }
}

object LanguageProbe {
    suspend fun probe(ctx: Context): InstalledLanguages {
        val (onDevice, installed, supported, note) = stt(ctx)
        val (engine, local) = tts(ctx)
        return InstalledLanguages(onDevice, installed, supported, note, engine, local)
    }

    private data class Stt(val onDevice: Boolean, val installed: List<String>, val supported: List<String>, val note: String?)

    private suspend fun stt(ctx: Context): Stt {
        if (Build.VERSION.SDK_INT < 33) return Stt(false, emptyList(), emptyList(), "needs Android 13+")
        if (!SpeechRecognizer.isOnDeviceRecognitionAvailable(ctx)) return Stt(false, emptyList(), emptyList(), null)
        val main = Handler(Looper.getMainLooper())
        val out = CompletableDeferred<Stt>()
        main.post {
            val r = SpeechRecognizer.createOnDeviceSpeechRecognizer(ctx)
            val i = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH)
                .putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
            r.checkRecognitionSupport(i, ctx.mainExecutor, object : RecognitionSupportCallback {
                override fun onSupportResult(s: RecognitionSupport) {
                    out.complete(Stt(true, s.installedOnDeviceLanguages.sorted(), s.supportedOnDeviceLanguages.sorted(), null))
                    r.destroy()
                }
                override fun onError(error: Int) {
                    out.complete(Stt(true, emptyList(), emptyList(), "support query error $error"))
                    r.destroy()
                }
            })
        }
        return withTimeoutOrNull(5_000) { out.await() } ?: Stt(true, emptyList(), emptyList(), "support query timed out")
    }

    private suspend fun tts(ctx: Context): Pair<String?, List<String>> {
        val ready = CompletableDeferred<Boolean>()
        val t = TextToSpeech(ctx) { ready.complete(it == TextToSpeech.SUCCESS) }
        return try {
            if (withTimeoutOrNull(5_000) { ready.await() } != true) return null to emptyList()
            val local = t.voices.orEmpty()
                .filter { !it.isNetworkConnectionRequired && TextToSpeech.Engine.KEY_FEATURE_NOT_INSTALLED !in it.features }
                .map { it.locale.toLanguageTag() }
                .distinct().sorted()
            t.defaultEngine to local
        } finally {
            t.shutdown()
        }
    }

    /**
     * Picks the installed tag that best matches a hint ("zh", "yue", "en-US", …): exact tag, then same
     * language+script/region family, then same language. Returns null when nothing installed matches,
     * so the caller falls back to the cloud engine instead of using a wrong language.
     */
    fun bestMatch(hint: String?, installed: List<String>): String? {
        if (hint.isNullOrBlank() || installed.isEmpty()) return null
        val want = Locale.forLanguageTag(normalize(hint))
        val cands = installed.map { it to Locale.forLanguageTag(it) }
        cands.firstOrNull { it.second.toLanguageTag().equals(want.toLanguageTag(), true) }?.let { return it.first }
        if (want.country.isNotEmpty()) {
            cands.firstOrNull { it.second.language == want.language && it.second.country == want.country }?.let { return it.first }
        }
        return cands.firstOrNull { it.second.language == want.language }?.first
    }

    /** Badge/Worker short codes → BCP-47. Cantonese is "yue" (Android usually reports yue-Hant-HK or zh-HK). */
    fun normalize(code: String): String = when (code.lowercase()) {
        "zh" -> "zh-CN"
        "yue", "zh-hk" -> "yue-HK"
        "en" -> "en-US"
        else -> code
    }
}
