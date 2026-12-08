package dev.pocketgrok.app.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.bluetooth.BluetoothManager
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.util.Log
import androidx.core.app.ServiceCompat
import androidx.lifecycle.LifecycleService
import androidx.lifecycle.lifecycleScope
import dev.pocketgrok.app.BuildConfig
import dev.pocketgrok.app.R
import dev.pocketgrok.app.audio.ImaAdpcm
import dev.pocketgrok.app.audio.Pcm
import dev.pocketgrok.app.ble.BadgeBleClient
import dev.pocketgrok.app.ble.BleProtocol
import dev.pocketgrok.app.ble.BleProtocol.StreamType
import dev.pocketgrok.app.lang.LanguageProbe
import dev.pocketgrok.app.lang.SttLangRouter
import dev.pocketgrok.app.net.TokenStore
import dev.pocketgrok.app.net.WorkerApi
import dev.pocketgrok.app.stt.AndroidOnDeviceStt
import dev.pocketgrok.app.stt.SttRouter
import dev.pocketgrok.app.tts.AndroidTts
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.atomic.AtomicBoolean

/**
 * meeting21: PTT + meetings over BLE, unlock relay, phone speaker + MeloTTS fallback.
 * Windowed on-device STT for meetings (25 s windows, 1 s overlap); cloud chunk fallback.
 */
class BadgeLinkService : LifecycleService() {
    private lateinit var ble: BadgeBleClient
    private lateinit var api: WorkerApi
    private lateinit var stt: SttRouter
    private lateinit var tts: AndroidTts
    private lateinit var tokens: TokenStore
    private var pollJob: Job? = null
    private var meetJob: Job? = null

    private class Stream(
        val type: StreamType,
        val st: ImaAdpcm.State,
        val pcm: Pcm.Accumulator,
        var nextSeq: Int,
        var lost: Int = 0,
        var audioMs: Long = 0,
    )
    private val streams = HashMap<Int, Stream>()
    private var bot = "pocket"
    private var lang: String? = null

    // Meeting state
    private var meetingId: String? = null
    private var meetSegSeq = 0
    private val meetSegments = JSONArray()
    private var meetWindowPcm = ShortArray(0)
    private var meetTakeMs = 0L
    private var meetAudioSamples = 0L
    private val meetLive = StringBuilder()
    private val unlockBusy = AtomicBoolean(false)
    @Volatile private var ttsStop = false   // meeting24: badge BOOT -> {t:tts_stop}

    override fun onCreate() {
        super.onCreate()
        tokens = TokenStore(this)
        api = WorkerApi(BuildConfig.WORKER_BASE_URL, tokens)
        ble = BadgeBleClient(this)
        stt = SttRouter(listOf(AndroidOnDeviceStt(this)))
        tts = AndroidTts(this)
        startInForeground()
        lifecycleScope.launch {
            if (SttLangRouter.current == null) {
                val l = LanguageProbe.probe(this@BadgeLinkService)
                SttLangRouter.current = SttLangRouter(l)
                Log.i("PocketLangs", "service probe: STT installed=${l.sttInstalled} onDevice=${l.sttOnDevice}")
            }
        }
        lifecycleScope.launch { ble.ctrl.collect { onCtrl(it) } }
        lifecycleScope.launch { ble.audio.collect { onAudio(it) } }
        lifecycleScope.launch {
            ble.link.collect { l ->
                Log.i(LANG, "link=${l.name} info=${ble.infoJson}")
                state.value = if (l == BadgeBleClient.Link.READY) "Linked (INFO ok)" else l.name
                liveTranscript.value = ""
                if (l == BadgeBleClient.Link.READY) {
                    val online = api.health().ok
                    Log.i(LANG, "hello send worker_ok=$online")
                    ble.sendCtrl(
                        JSONObject().put("t", "hello").put("proto", BleProtocol.PROTO)
                            .put("online", online).put("worker_ok", online)
                            .put("time", System.currentTimeMillis() / 1000),
                    )
                    startPolling(continuous = true)
                } else {
                    pollJob?.cancel()
                }
            }
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        intent?.getStringExtra(EXTRA_ADDRESS)?.let { addr ->
            val bm = getSystemService(BluetoothManager::class.java)
            Log.i(LANG, "service start connect addr=$addr")
            runCatching { ble.connect(bm.adapter.getRemoteDevice(addr)) }
                .onFailure { Log.e(LANG, "connect failed: ${it.message}", it) }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        pollJob?.cancel(); meetJob?.cancel(); ble.close(); tts.close(); super.onDestroy()
    }

    private fun startInForeground() {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CH, getString(R.string.fgs_channel), NotificationManager.IMPORTANCE_LOW),
        )
        val n = Notification.Builder(this, CH).setContentTitle(getString(R.string.app_name))
            .setContentText(getString(R.string.fgs_text))
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth).setOngoing(true).build()
        ServiceCompat.startForeground(this, 1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
    }

    private fun onCtrl(m: JSONObject) {
        when (m.optString("t")) {
            "ptt_start" -> {
                bot = m.optString("bot", "pocket")
                lang = m.optString("lang").ifEmpty { null }
                ble.setStreaming(true)
                state.value = "LISTENING"
            }
            "ptt_end" -> { /* audio END frame finishes the stream */ }
            "meeting_start" -> lifecycleScope.launch { startMeeting(m) }
            "meeting_stop" -> lifecycleScope.launch { stopMeeting(m) }
            "choice" -> lifecycleScope.launch { onChoice(m) }
            "unlock" -> lifecycleScope.launch { onUnlockCtrl(m) }
            "poll" -> startPolling(continuous = false)
            "hb" -> { /* ignore */ }
            "tts_stop" -> { ttsStop = true; Log.i(LANG, "TTS stop requested by badge (BOOT)") }
            "cred" -> {
                // meeting23: per-device Worker credential from the bonded badge. Never logged.
                val tok = m.optString("token")
                val dev = m.optString("device_id")
                if (tok.length == 64 && dev.isNotEmpty()) {
                    val changed = tokens.token != tok || tokens.deviceId != dev
                    tokens.token = tok; tokens.deviceId = dev
                    Log.i(LANG, "cred stored from badge device_id=$dev len=${tok.length} changed=$changed")
                } else {
                    Log.i(LANG, "cred ignored (bad shape) device_id=$dev len=${tok.length}")
                }
            }
        }
    }

    private fun onAudio(f: BleProtocol.AudioFrame) {
        if (f.isStart) {
            streams[f.streamId] = Stream(
                f.type, ImaAdpcm.State(f.startPredictor ?: 0, f.startIndex ?: 0),
                Pcm.Accumulator(), f.seq,
            )
        }
        val s = streams[f.streamId] ?: return
        if (f.seq != s.nextSeq) s.lost += (f.seq - s.nextSeq) and 0xffff
        s.nextSeq = (f.seq + 1) and 0xffff
        val out = ShortArray(f.nSamples)
        ImaAdpcm.decode(f.payload, 0, f.nSamples, s.st, out)
        s.pcm.add(out)
        s.audioMs += f.nSamples * 1000L / Pcm.RATE
        when (s.type) {
            StreamType.MEETING -> {
                meetAudioSamples += f.nSamples.toLong()
                appendMeetWindow(out)
            }
            StreamType.UNLOCK -> { /* accumulate until END */ }
            else -> {}
        }
        if (f.isEnd) {
            streams.remove(f.streamId)
            ble.setStreaming(false)
            when (s.type) {
                StreamType.PTT -> lifecycleScope.launch { finishPtt(s.pcm.samples()) }
                StreamType.UNLOCK -> lifecycleScope.launch { finishUnlockPassphrase(s.pcm.samples()) }
                StreamType.MEETING -> { /* stopMeeting handles finalize */ }
                else -> {}
            }
        }
    }

    private suspend fun finishPtt(pcm: ShortArray) {
        state.value = "STT"
        val local = stt.transcribe(pcm, lang)
        state.value = if (local != null) "TEXT" else "CLOUD_STT"
        var r = if (local != null) api.postText(local.text, bot, lang, local.engine, local.ms)
        else api.postUtterance(Pcm.toWav(pcm), bot, lang)
        if (local != null && (r.code == 404 || r.code == 405)) {
            Log.w(TAG, "/v1/text ${r.code}; falling back to /v1/utterance")
            r = api.postUtterance(Pcm.toWav(pcm), bot, lang)
        }
        Log.i(LANG, "PTT upload ${if (local != null) "/v1/text" else "/v1/utterance"} -> ${r.code} token=${if (api.hasToken()) "present" else "MISSING"}")
        val turnId = r.json()?.optString("turn_id").orEmpty()
        ble.sendCtrl(JSONObject().put("t", "turn_ack").put("turn_id", turnId).put("ok", r.ok).put("code", r.code)
            .put("error", r.json()?.optString("error").orEmpty()))
        if (!r.ok) {
            ble.sendCtrl(JSONObject().put("t", "err").put("code", r.code).put("msg", when {
                r.code == 401 -> "Phone not authorized (401)"
                r.code == 403 && r.json()?.optString("error") == "elevation_required" -> "Unlock to use this bot"
                else -> "Send failed (${r.code})"
            }))
            state.value = "ERROR_${r.code}"
            return
        }
        state.value = "WAITING_REPLY"
        startPolling(continuous = false)
    }

    // ---- Meetings (windowed STT) ----
    private suspend fun startMeeting(m: JSONObject) {
        bot = m.optString("bot", "meeting")
        lang = m.optString("lang").ifEmpty { null }
        meetSegSeq = 0
        while (meetSegments.length() > 0) meetSegments.remove(0)
        meetWindowPcm = ShortArray(0)
        meetAudioSamples = 0
        meetLive.clear()
        liveTranscript.value = ""
        state.value = "MEETING_START"
        ble.setStreaming(true)
        val r = api.meetingStart(bot, lang)
        val id = r.json()?.optString("meeting_id").orEmpty()
        if (!r.ok || id.isEmpty()) {
            ble.sendCtrl(JSONObject().put("t", "err").put("code", r.code).put("msg", "Meeting start failed"))
            state.value = "ERROR_MEET_START"
            return
        }
        meetingId = id
        ble.sendCtrl(JSONObject().put("t", "meeting_ack").put("meeting_id", id))
        state.value = "MEETING"
        Log.i(TAG, "meeting started id=$id")
        // Windowed STT loop while meeting audio arrives
        meetJob?.cancel()
        meetJob = lifecycleScope.launch {
            while (isActive && meetingId == id) {
                delay(2_000)
                flushMeetWindow(final = false)
            }
        }
    }

    private fun appendMeetWindow(chunk: ShortArray) {
        val joined = ShortArray(meetWindowPcm.size + chunk.size)
        System.arraycopy(meetWindowPcm, 0, joined, 0, meetWindowPcm.size)
        System.arraycopy(chunk, 0, joined, meetWindowPcm.size, chunk.size)
        meetWindowPcm = joined
    }

    private suspend fun flushMeetWindow(final: Boolean) {
        val winSamples = WINDOW_S * Pcm.RATE
        val overlap = OVERLAP_S * Pcm.RATE
        while (meetWindowPcm.size >= winSamples || (final && meetWindowPcm.isNotEmpty())) {
            val n = if (meetWindowPcm.size >= winSamples) winSamples else meetWindowPcm.size
            val slice = meetWindowPcm.copyOfRange(0, n)
            val keepFrom = if (final) n else (n - overlap).coerceAtLeast(0)
            meetWindowPcm = if (keepFrom < meetWindowPcm.size) meetWindowPcm.copyOfRange(keepFrom, meetWindowPcm.size)
            else ShortArray(0)
            val t0 = meetSegSeq * (WINDOW_S - OVERLAP_S) * 1000L
            val text = stt.transcribe(slice, lang)?.text?.trim().orEmpty().ifEmpty {
                // Cloud fallback: upload as meeting chunk WAV (Worker STT) then also keep empty local seg
                val mid = meetingId ?: return
                val wav = Pcm.toWav(slice)
                api.meetingChunk(mid, meetSegSeq, wav)
                ""
            }
            if (text.isNotEmpty()) {
                meetSegments.put(
                    JSONObject().put("seq", meetSegSeq).put("t0_ms", t0)
                        .put("t1_ms", t0 + n * 1000L / Pcm.RATE).put("text", text),
                )
                if (meetLive.isNotEmpty()) meetLive.append(' ')
                meetLive.append(text)
                liveTranscript.value = meetLive.toString()
                ble.sendCtrl(JSONObject().put("t", "status").put("text", "Transcribing..."))
            }
            meetSegSeq++
            if (final && meetWindowPcm.isEmpty()) break
            if (!final && meetWindowPcm.size < winSamples) break
        }
    }

    private suspend fun stopMeeting(m: JSONObject) {
        meetJob?.cancel()
        meetTakeMs = m.optLong("take_ms", 0)
        if (m.optBoolean("abort")) {
            meetingId = null
            state.value = "READY"
            return
        }
        state.value = "MEETING_STOP"
        flushMeetWindow(final = true)
        val mid = meetingId
        if (mid.isNullOrEmpty()) {
            ble.sendCtrl(JSONObject().put("t", "err").put("msg", "No meeting id"))
            state.value = "ERROR_MEET"
            return
        }
        val audioMs = meetAudioSamples * 1000L / Pcm.RATE
        Log.i(TAG, "meeting stop id=$mid take_ms=$meetTakeMs audio_ms=$audioMs segs=${meetSegments.length()}")
        ble.sendCtrl(
            JSONObject().put("t", "status").put("text", "Uploading transcript...")
                .put("audio_ms", audioMs).put("take_ms", meetTakeMs),
        )
        val r = api.meetingText(mid, meetSegments, final = true, takeMs = meetTakeMs)
        if (!r.ok) {
            // Fallback: end via classic /end so Worker STT runs on any uploaded chunks
            api.meetingEnd(mid, meetTakeMs)
        }
        ble.sendCtrl(
            JSONObject().put("t", "status")
                .put("text", "Working...").put("audio_ms", audioMs).put("take_ms", meetTakeMs),
        )
        state.value = "WAITING_REPLY"
        startPolling(continuous = false)
        meetingId = null
    }

    private suspend fun onChoice(m: JSONObject) {
        val id = m.optString("id")
        val value = m.optString("value")
        Log.i(TAG, "choice id=$id value=$value")
        if (id.startsWith("meeting_summary:") && value == "yes") {
            val mid = id.removePrefix("meeting_summary:")
            ble.sendCtrl(JSONObject().put("t", "status").put("text", "Summary is coming..."))
            val r = api.meetingSummarize(mid)
            if (!r.ok) ble.sendCtrl(JSONObject().put("t", "err").put("code", r.code).put("msg", "Summary failed"))
            startPolling(continuous = false)
        }
    }

    // ---- Unlock over BLE ----
    private suspend fun onUnlockCtrl(m: JSONObject) {
        val method = m.optString("method")
        when (method) {
            "pattern", "pin" -> {
                if (!m.optBoolean("ok")) return
                val ts = m.optLong("ts")
                val hmac = m.optString("hmac")
                if (ts > 0 && hmac.isNotEmpty()) {
                    val r = api.unlockPattern(ts, hmac)
                    Log.i(TAG, "unlock pattern notify HTTP ${r.code}")
                }
                // Badge already unlocked locally; confirm
                ble.sendCtrl(JSONObject().put("t", "lock").put("locked", false))
            }
            "passphrase" -> {
                // Audio frames follow as UNLOCK stream
                state.value = "UNLOCK_LISTEN"
            }
        }
    }

    private suspend fun finishUnlockPassphrase(pcm: ShortArray) {
        if (!unlockBusy.compareAndSet(false, true)) return
        try {
            state.value = "UNLOCK_CHECK"
            val r = api.unlockPassphrase(Pcm.toWav(pcm))
            if (r.ok) {
                ble.sendCtrl(JSONObject().put("t", "lock").put("locked", false))
                state.value = "READY"
            } else {
                val msg = r.json()?.optString("error") ?: "Unlock failed"
                ble.sendCtrl(JSONObject().put("t", "err").put("code", r.code).put("msg", msg.take(80)))
                ble.sendCtrl(JSONObject().put("t", "lock").put("locked", true))
                state.value = "ERROR_UNLOCK"
            }
        } finally {
            unlockBusy.set(false)
        }
    }

    // ---- Mailbox / TTS ----
    private fun startPolling(continuous: Boolean) {
        if (pollJob?.isActive == true && continuous) return
        pollJob?.cancel()
        pollJob = lifecycleScope.launch {
            val until = if (continuous) Long.MAX_VALUE else System.currentTimeMillis() + 90_000
            while (isActive && System.currentTimeMillis() < until) {
                if (ble.link.value == BadgeBleClient.Link.READY) {
                    for (rep in api.mailbox()) deliver(rep)
                }
                delay(if (continuous) 2_000 else 1_000)
            }
        }
    }

    private suspend fun deliver(rep: JSONObject) {
        state.value = "REPLY"
        val text = rep.optString("text")
        val noTts = rep.optBoolean("no_tts")
        val replyLang = rep.optString("lang").ifEmpty { null }
        ble.sendCtrl(
            JSONObject().put("t", "reply").put("id", rep.optLong("id")).put("bot", rep.optString("bot"))
                .put("text", text).put("no_tts", noTts).put("choice", rep.opt("choice")),
        )
        if (noTts) {
            state.value = "READY"
            return
        }
        // meeting24: badge speaker only (user choice) - nothing plays on the phone in BT mode.
        // Source: phone TTS (synthesizeToFile -> WAV -> 16 kHz) when the reply language voice is installed,
        // else the Worker's MeloTTS WAV for this reply id.
        val t0 = System.currentTimeMillis()
        var pcm = tts.synthesize(text, replyLang)
        var source = "phone-tts"
        if (pcm == null || pcm.isEmpty()) {
            val wav = api.audioBytes(rep.optLong("id"))
            val isWav = wav != null && wav.size > 44 && String(wav, 0, 4) == "RIFF"
            if (isWav) {
                val (samples, rate) = Pcm.fromWav(wav!!)
                pcm = Pcm.resample(samples, rate, Pcm.RATE)
                source = "worker-melotts"
            } else {
                Log.i(LANG, "TTS none for reply ${rep.optLong("id")} lang=$replyLang (phone voice missing, worker audio ${if (wav == null) "unavailable" else "not WAV"})")
                pcm = null
            }
        }
        if (pcm == null || pcm.isEmpty()) {
            state.value = "READY"
            return
        }
        Log.i(LANG, "TTS source=$source lang=$replyLang samples=${pcm.size} synth_ms=${System.currentTimeMillis() - t0}")
        streamTts(pcm, rep.optLong("id"))
        state.value = "READY"
    }

    private fun playOnPhone(pcm: ShortArray) {
        lifecycleScope.launch(Dispatchers.IO) {
            runCatching {
                val atr = AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_ASSISTANCE_NAVIGATION_GUIDANCE)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build()
                val fmt = AudioFormat.Builder().setSampleRate(Pcm.RATE)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build()
                val min = AudioTrack.getMinBufferSize(Pcm.RATE, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT)
                val track = AudioTrack.Builder().setAudioAttributes(atr).setAudioFormat(fmt)
                    .setBufferSizeInBytes(maxOf(min, pcm.size * 2)).setTransferMode(AudioTrack.MODE_STATIC).build()
                track.write(pcm, 0, pcm.size)
                track.play()
                delay(pcm.size * 1000L / Pcm.RATE + 200)
                track.release()
            }.onFailure { Log.w(TAG, "phone play failed", it) }
        }
    }

    private suspend fun streamTts(pcmIn: ShortArray, replyId: Long) {
        val maxSamples = Pcm.RATE * 120   // badge PSRAM buffer cap (meeting24)
        val pcm = if (pcmIn.size > maxSamples) {
            Log.i(LANG, "TTS truncated ${pcmIn.size} -> $maxSamples samples (120 s badge cap)")
            pcmIn.copyOf(maxSamples)
        } else pcmIn
        val sid = (replyId and 0xffff).toInt()
        ttsStop = false
        val t0 = System.currentTimeMillis()
        val fail0 = ble.writeFailures
        ble.sendCtrl(
            JSONObject().put("t", "tts_begin").put("reply_id", replyId).put("stream_id", sid).put("samples", pcm.size),
        )
        ble.setStreaming(true)
        val st = ImaAdpcm.State(pcm.firstOrNull()?.toInt() ?: 0, 0)
        var off = 0
        var seq = 0
        var bytes = 0L
        var aborted = false
        while (off < pcm.size) {
            if (ttsStop || ble.link.value != BadgeBleClient.Link.READY) { aborted = true; break }
            val start = off == 0
            val startPred = st.predictor
            val startIdx = st.index
            val n = minOf(BleProtocol.samplesPerFrame(ble.mtu, start), pcm.size - off)
            val enc = ImaAdpcm.encode(pcm, off, n, st)
            off += n
            var flags = 0
            if (start) flags = flags or BleProtocol.Flag.START
            if (off >= pcm.size) flags = flags or BleProtocol.Flag.END
            val frame = BleProtocol.AudioFrame(StreamType.TTS, flags, sid, seq++, n, startPred, startIdx, enc)
            bytes += BleProtocol.build(frame).size
            ble.sendAudio(frame)
            // Pace by the write queue: keep at most ~32 frames (~1 s of audio) queued ahead of the link.
            if (seq % 32 == 0) ble.flush()
        }
        if (aborted && seq > 0) {
            ble.sendAudio(BleProtocol.AudioFrame(StreamType.TTS, BleProtocol.Flag.ABORT, sid, seq++, 0, null, null, ByteArray(0)))
        }
        ble.sendCtrl(JSONObject().put("t", "tts_end").put("stream_id", sid).put("aborted", aborted))
        ble.flush()
        ble.setStreaming(false)
        val ms = System.currentTimeMillis() - t0
        val audioMs = off * 1000L / Pcm.RATE
        Log.i(LANG, "TTS sent reply=$replyId frames=$seq bytes=$bytes audio_ms=$audioMs send_ms=$ms " +
            "mtu=${ble.mtu} write_failures=${ble.writeFailures - fail0} aborted=$aborted")
    }

    companion object {
        private const val TAG = "BadgeLink"
        private const val LANG = "PocketLangs"
        private const val CH = "badge_link"
        private const val WINDOW_S = 25
        private const val OVERLAP_S = 1
        const val EXTRA_ADDRESS = "address"
        val state = MutableStateFlow("DISCONNECTED")
        val liveTranscript = MutableStateFlow("")
        fun start(ctx: Context, address: String) =
            ctx.startForegroundService(Intent(ctx, BadgeLinkService::class.java).putExtra(EXTRA_ADDRESS, address))
    }
}
