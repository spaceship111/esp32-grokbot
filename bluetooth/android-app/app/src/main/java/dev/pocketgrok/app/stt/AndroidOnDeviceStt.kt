package dev.pocketgrok.app.stt

import android.content.Context
import android.content.Intent
import android.media.AudioFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.speech.RecognitionListener
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import androidx.annotation.RequiresApi
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import java.io.FileOutputStream

/**
 * Android on-device recognizer fed with badge audio through a pipe (EXTRA_AUDIO_SOURCE, API 33+).
 * [U] Must be verified on the Fold7's recognizer: isOnDeviceRecognitionAvailable + audio-source support.
 * SpeechRecognizer must be created and used on the main thread.
 */
class AndroidOnDeviceStt(private val ctx: Context) : SttEngine {
    override val id = "android-ondevice"
    private val main = Handler(Looper.getMainLooper())

    override suspend fun available(): Boolean =
        Build.VERSION.SDK_INT >= 33 && SpeechRecognizer.isOnDeviceRecognitionAvailable(ctx)

    override fun open(langHint: String?): SttSession {
        if (Build.VERSION.SDK_INT < 33) error("on-device STT with an audio source needs API 33+")
        return Session(langHint)
    }

    @RequiresApi(33)
    private inner class Session(private val lang: String?) : SttSession {
        private val pipe = ParcelFileDescriptor.createPipe()
        private val sink = FileOutputStream(pipe[1].fileDescriptor)
        private val done = CompletableDeferred<SttResult?>()
        private val t0 = System.currentTimeMillis()
        private var rec: SpeechRecognizer? = null

        init {
            main.post {
                val r = SpeechRecognizer.createOnDeviceSpeechRecognizer(ctx)
                rec = r
                r.setRecognitionListener(object : RecognitionListener {
                    override fun onResults(b: Bundle) {
                        val text = b.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)?.firstOrNull().orEmpty()
                        done.complete(SttResult(text, id, System.currentTimeMillis() - t0, lang))
                    }
                    override fun onError(error: Int) { done.complete(null) }
                    override fun onReadyForSpeech(p: Bundle?) {}
                    override fun onBeginningOfSpeech() {}
                    override fun onRmsChanged(v: Float) {}
                    override fun onBufferReceived(b: ByteArray?) {}
                    override fun onEndOfSpeech() {}
                    override fun onPartialResults(b: Bundle?) {}
                    override fun onEvent(t: Int, b: Bundle?) {}
                })
                val i = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH).apply {
                    putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
                    lang?.let { putExtra(RecognizerIntent.EXTRA_LANGUAGE, bcp47(it)) }
                    putExtra(RecognizerIntent.EXTRA_AUDIO_SOURCE, pipe[0])
                    putExtra(RecognizerIntent.EXTRA_AUDIO_SOURCE_ENCODING, AudioFormat.ENCODING_PCM_16BIT)
                    putExtra(RecognizerIntent.EXTRA_AUDIO_SOURCE_SAMPLING_RATE, 16_000)
                    putExtra(RecognizerIntent.EXTRA_AUDIO_SOURCE_CHANNEL_COUNT, 1)
                }
                r.startListening(i)
            }
        }

        override fun feed(pcm: ShortArray, n: Int) {
            val b = ByteArray(n * 2)
            for (k in 0 until n) { b[2 * k] = pcm[k].toByte(); b[2 * k + 1] = (pcm[k].toInt() shr 8).toByte() }
            runCatching { sink.write(b) }
        }

        override suspend fun finish(): SttResult? {
            runCatching { sink.close(); pipe[1].close() }   // EOF tells the recognizer the take is over
            val r = withTimeoutOrNull(8_000) { done.await() }
            main.post { rec?.destroy() }
            return r
        }

        override fun cancel() { runCatching { sink.close() }; main.post { rec?.cancel(); rec?.destroy() } }
    }

    private fun bcp47(l: String) = dev.pocketgrok.app.lang.LanguageProbe.normalize(l)
}
