package dev.pocketgrok.app.net

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import android.util.Log
import java.net.HttpURLConnection
import java.net.URL

/**
 * pocket-grok Worker client. Existing routes (1.5.9) + the two proposed 1.6.0 routes (/v1/text, meeting /text).
 * HttpURLConnection keeps connections alive per host, so each call skips the TLS handshake the badge pays today.
 */
class WorkerApi(private val base: String, private val tokens: TokenStore) {
    private companion object { const val LOG = "PocketLangs" }
    data class Resp(val code: Int, val body: String) {
        val ok get() = code in 200..299
        fun json() = runCatching { JSONObject(body) }.getOrNull()
    }

    fun hasToken() = !tokens.token.isNullOrEmpty()

    private fun route(path: String) = path.substringBefore('?')

    /** meeting23: one PocketLangs line per Worker call. Never logs the token or 2xx bodies. */
    private fun logCall(method: String, path: String, code: Int, body: String, sent: Int) {
        val quietPoll = code in 200..299 && path.startsWith("/v1/mailbox/")
        if (quietPoll) return
        val err = if (code >= 400) " err=" + body.replace("\n", " ").take(120) else ""
        Log.i(LOG, "HTTP $method ${route(path)} -> $code sent=${sent}B token=${if (hasToken()) "present" else "MISSING"} dev=$dev$err")
    }
    private val dev get() = tokens.deviceId

    private suspend fun call(method: String, path: String, body: ByteArray? = null, type: String? = null,
                             headers: Map<String, String> = emptyMap()): Resp = withContext(Dispatchers.IO) {
        val c = (URL(base + path).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 8_000; readTimeout = 20_000
            setRequestProperty("Authorization", "Bearer ${tokens.token.orEmpty()}")
            setRequestProperty("X-Device-Id", dev)
            headers.forEach { (k, v) -> setRequestProperty(k, v) }
            if (body != null) { doOutput = true; setRequestProperty("Content-Type", type ?: "application/json") }
        }
        try {
            body?.let { c.outputStream.use { o -> o.write(it) } }
            val code = c.responseCode
            val s = (if (code >= 400) c.errorStream else c.inputStream)?.bufferedReader()?.use { it.readText() }.orEmpty()
            logCall(method, path, code, s, body?.size ?: 0)
            Resp(code, s)
        } catch (e: Exception) {
            Log.i(LOG, "HTTP $method ${route(path)} -> EXC ${e.javaClass.simpleName}: ${e.message?.take(80)}")
            Resp(-1, e.javaClass.simpleName)
        } finally { c.disconnect() }
    }

    // ---- existing routes ----
    suspend fun health() = call("GET", "/health")

    /** Cloud STT fallback: WAV → Worker Whisper → bot (unchanged badge path). */
    suspend fun postUtterance(wav: ByteArray, bot: String, lang: String?) =
        call("POST", "/v1/utterance" + (lang?.let { "?lang=$it" } ?: ""), wav, "audio/wav", mapOf("X-Bot" to bot))

    /** client=badge: same rows the badge would get (skips no_badge transcript rows). */
    suspend fun mailbox(): List<JSONObject> {
        val r = call("GET", "/v1/mailbox/$dev?client=badge")
        val arr = r.json()?.optJSONArray("replies") ?: JSONArray()
        return (0 until arr.length()).map { arr.getJSONObject(it) }
    }

    suspend fun audioFor(replyId: Long) = call("GET", "/v1/audio/$dev/$replyId")
    suspend fun meetingStart(bot: String, lang: String?) =
        call("POST", "/v1/meeting/$dev/start" + (lang?.let { "?lang=$it" } ?: ""), ByteArray(0), "application/json", mapOf("X-Bot" to bot))
    suspend fun meetingChunk(id: String, seq: Int, wav: ByteArray) = call("POST", "/v1/meeting/$dev/$id/chunk?seq=$seq", wav, "audio/wav")
    suspend fun meetingEnd(id: String, takeMs: Long) =
        call("POST", "/v1/meeting/$dev/$id/end", JSONObject().put("take_ms", takeMs).toString().toByteArray())

    // ---- proposed Worker 1.6.0 (not deployed) ----
    suspend fun postText(text: String, bot: String, lang: String?, engine: String, sttMs: Long) =
        call("POST", "/v1/text", JSONObject().put("text", text).put("bot", bot).put("lang", lang)
            .put("source", "phone-stt").put("engine", engine).put("stt_ms", sttMs).toString().toByteArray())

    suspend fun meetingText(id: String, segments: JSONArray, final: Boolean, takeMs: Long) =
        call("POST", "/v1/meeting/$dev/$id/text", JSONObject().put("segments", segments).put("final", final)
            .put("take_ms", takeMs).toString().toByteArray())

    suspend fun meetingSummarize(id: String) =
        call("POST", "/v1/meeting/$dev/$id/summarize", ByteArray(0), "application/json")

    /** Pattern/PIN elevation notify (badge already unlocked locally). */
    suspend fun unlockPattern(ts: Long, hmac: String) =
        call("POST", "/v1/unlock/$dev",
            JSONObject().put("method", "pattern").put("ts", ts).put("hmac", hmac).toString().toByteArray())

    /** Passphrase WAV unlock. */
    suspend fun unlockPassphrase(wav: ByteArray) =
        call("POST", "/v1/passphrase/$dev/unlock", wav, "audio/wav")

    /** Raw MeloTTS / reply audio bytes (WAV or MP3). null on failure. */
    suspend fun audioBytes(replyId: Long): ByteArray? = withContext(Dispatchers.IO) {
        val c = (URL("$base/v1/audio/$dev/$replyId").openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"; connectTimeout = 8_000; readTimeout = 30_000
            setRequestProperty("Authorization", "Bearer ${tokens.token.orEmpty()}")
            setRequestProperty("X-Device-Id", dev)
        }
        try {
            if (c.responseCode !in 200..299) return@withContext null
            c.inputStream.use { it.readBytes() }
        } catch (_: Exception) { null } finally { c.disconnect() }
    }

}
