package dev.pocketgrok.app.ui

import android.Manifest
import android.bluetooth.le.ScanFilter
import android.companion.AssociationInfo
import android.companion.AssociationRequest
import android.companion.BluetoothLeDeviceFilter
import android.companion.CompanionDeviceManager
import android.content.Intent
import android.content.IntentSender
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.os.ParcelUuid
import android.speech.ModelDownloadListener
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.IntentSenderRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import dev.pocketgrok.app.ble.BleProtocol
import dev.pocketgrok.app.lang.InstalledLanguages
import dev.pocketgrok.app.lang.LanguageProbe
import dev.pocketgrok.app.lang.Route
import dev.pocketgrok.app.lang.SttLangRouter
import dev.pocketgrok.app.net.TokenStore
import dev.pocketgrok.app.service.BadgeLinkService
import java.util.Locale

/** "en-US - English (United States)" */
private fun langLabel(tag: String): String =
    Locale.forLanguageTag(tag).getDisplayName(Locale.getDefault()).let { if (it.isBlank()) tag else "$tag - $it" }

class MainActivity : ComponentActivity() {
    private val perms = buildList {
        add(Manifest.permission.BLUETOOTH_CONNECT); add(Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= 31) add(Manifest.permission.BLUETOOTH_SCAN)
        if (Build.VERSION.SDK_INT >= 33) add(Manifest.permission.POST_NOTIFICATIONS)
    }.toTypedArray()

    private val askPerms = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { granted ->
        Log.i(LANG_TAG, "perms " + granted.entries.joinToString { "${it.key.substringAfterLast('.')}=${it.value}" })
        if (granted.entries.any { !it.value && it.key.contains("BLUETOOTH") }) {
            pairStatus = "Bluetooth permission denied. Pairing needs Nearby devices / Bluetooth."
        }
    }

    /** Status line under the Pair badge button; null = nothing to show. */
    private var pairStatus by mutableStateOf<String?>(null)
    private val main = Handler(Looper.getMainLooper())
    private val pairTimeout = Runnable {
        pairStatus = "No badge found. The badge needs the Bluetooth firmware. Press Back to close the search window if it is still open."
    }

    /** Bumped in onResume; each bump re-probes languages and rebuilds the STT routing table. */
    private var probeGen by mutableIntStateOf(0)
    /** Status line under "Download Mandarin speech pack"; null = nothing to show. */
    private var dlStatus by mutableStateOf<String?>(null)
    private var dlRecognizer: SpeechRecognizer? = null

    override fun onResume() {
        super.onResume()
        probeGen++
    }

    private fun pairDone(msg: String) {
        main.removeCallbacks(pairTimeout)
        pairStatus = msg
    }

    private val chooser = registerForActivityResult(ActivityResultContracts.StartIntentSenderForResult()) { res ->
        val data = res.data
        if (res.resultCode != RESULT_OK || data == null) {
            pairDone("Pairing cancelled.")
            return@registerForActivityResult
        }
        val mac = if (Build.VERSION.SDK_INT >= 33) {
            data.getParcelableExtra(CompanionDeviceManager.EXTRA_ASSOCIATION, AssociationInfo::class.java)
                ?.deviceMacAddress?.toString()?.uppercase()
        } else {
            @Suppress("DEPRECATION")
            data.getParcelableExtra<android.bluetooth.le.ScanResult>(CompanionDeviceManager.EXTRA_DEVICE)?.device?.address
        }
        if (mac != null) {
            Log.i(LANG_TAG, "CDM association ok mac=$mac - connecting, waiting for INFO read")
            pairDone("Connecting to $mac (linked after INFO read)...")
            BadgeLinkService.start(this, mac)
        } else {
            Log.i(LANG_TAG, "CDM association finished but no MAC")
            pairDone("Pairing finished but no badge address was returned.")
        }
        // TODO: cdm.startObservingDevicePresence(mac) (API 31-35) / ObservingDevicePresenceRequest (API 36)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        val tokens = TokenStore(this)
        intent?.data?.fragment?.let { tokens.enrollFromFragment(it) }   // pocketgrok://pair#token=… (no logging)
        askPerms.launch(perms)
        setContent {
            // Explicit light scheme + Scaffold: solid background and readable text. Before this, Compose text
            // (default black) was drawn straight on the dark window with no Surface, so only the button showed.
            MaterialTheme(colorScheme = lightColorScheme()) {
                val link by BadgeLinkService.state.collectAsState()
    val liveTx by BadgeLinkService.liveTranscript.collectAsState()
                var langs by remember { mutableStateOf<InstalledLanguages?>(null) }
                var routes by remember { mutableStateOf<List<Pair<String, Route>>?>(null) }
                LaunchedEffect(probeGen) {
                    if (probeGen == 0) return@LaunchedEffect   // first onResume (app start) triggers the probe
                    val l = LanguageProbe.probe(this@MainActivity)
                    val router = SttLangRouter(l)
                    SttLangRouter.current = router
                    langs = l
                    routes = router.table()
                    Log.i(LANG_TAG, "probe #$probeGen")
                    Log.i(LANG_TAG, "STT onDevice=${l.sttOnDevice} installed=${l.sttInstalled} note=${l.sttNote}")
                    Log.i(LANG_TAG, "STT supported (downloadable)=${l.sttSupported}")
                    Log.i(LANG_TAG, "TTS engine=${l.ttsEngine} local(${l.ttsLocal.size})=${l.ttsLocal}")
                    for ((tag, r) in routes.orEmpty()) {
                        Log.i(LANG_TAG, "ROUTE $tag -> ${routeLabel(r)}" + (router.onDeviceTag(tag)?.let { " (model $it)" } ?: ""))
                    }
                }
                Scaffold(
                    modifier = Modifier.fillMaxSize(),
                    containerColor = MaterialTheme.colorScheme.background,
                    contentColor = MaterialTheme.colorScheme.onBackground,
                    contentWindowInsets = WindowInsets.safeDrawing,   // system bars + display cutout + IME
                ) { inner ->
                    // One plain scrolling list; the Pair badge button is a normal row, nothing overlays it.
                    LazyColumn(
                        Modifier.fillMaxSize().padding(inner),
                        contentPadding = PaddingValues(horizontal = 24.dp, vertical = 16.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        item { Text("Pocket Grok badge", style = MaterialTheme.typography.headlineSmall) }
                        item { SectionLabel("Badge") }
                        item { Text("Link: $link" /* meeting21 */) }
                        item { Text(if (tokens.token.isNullOrEmpty()) "Worker token: not enrolled" else "Worker token: enrolled") }
                        item { Button(onClick = { associate() }) { Text("Pair badge") } }
                        pairStatus?.let { st -> item { Text(st, color = MaterialTheme.colorScheme.primary) } }
            if (liveTx.isNotBlank()) item { Text("Meeting: $liveTx", color = MaterialTheme.colorScheme.secondary, maxLines = 8) }
                        val l = langs
                        if (l == null) {
                            item { Text("Checking installed speech languages...") }
                        } else {
                            item { SectionLabel("Speech recognition (STT), on-device: ${l.sttInstalled.size}") }
                            when {
                                !l.sttOnDevice -> item { Text("On-device recognition unavailable") }
                                l.sttInstalled.isEmpty() -> item { Text("None installed") }
                                else -> items(l.sttInstalled) { Text(langLabel(it)) }
                            }
                            l.sttNote?.let { n -> item { Text("($n)") } }
                            item { SectionLabel("Routing (speech recognition)") }
                            items(routes.orEmpty()) { (tag, r) -> Text("${langLabel(tag)}: ${routeLabel(r)}") }
                            item { Button(onClick = { downloadMandarin() }) { Text("Download Mandarin speech pack") } }
                            dlStatus?.let { st -> item { Text(st, color = MaterialTheme.colorScheme.primary) } }
                            item { SectionLabel("Text-to-speech (TTS), ${l.ttsEngine ?: "no engine"}: ${l.ttsLocal.size}") }
                            if (l.ttsLocal.isEmpty()) item { Text("None installed") }
                            else items(l.ttsLocal) { Text(langLabel(it)) }
                        }
                    }
                }
            }
        }
    }

    /**
     * Asks the phone's on-device recognizer to download the Mandarin model (API 33+). The routing table
     * refreshes on the next onResume (e.g. after the system download prompt closes).
     */
    private fun downloadMandarin() {
        if (Build.VERSION.SDK_INT < 33) { dlStatus = "Needs Android 13 or newer."; return }
        try {
            if (!SpeechRecognizer.isOnDeviceRecognitionAvailable(this)) {
                dlStatus = "On-device speech recognition is not available on this phone."
                return
            }
            dlRecognizer?.destroy()
            val r = SpeechRecognizer.createOnDeviceSpeechRecognizer(this)
            dlRecognizer = r
            val i = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH)
                .putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
                .putExtra(RecognizerIntent.EXTRA_LANGUAGE, MANDARIN)
            if (Build.VERSION.SDK_INT >= 34) {
                r.triggerModelDownload(i, mainExecutor, object : ModelDownloadListener {
                    override fun onProgress(completedPercent: Int) { dlStatus = "Downloading Mandarin: $completedPercent%" }
                    override fun onSuccess() { dlStatus = "Mandarin speech pack installed."; probeGen++ }
                    override fun onScheduled() { dlStatus = "Mandarin download scheduled (the phone will download it later, e.g. on Wi-Fi)." }
                    override fun onError(error: Int) { dlStatus = "Mandarin download failed (error $error)." }
                })
                dlStatus = "Mandarin download requested..."
            } else {
                r.triggerModelDownload(i)
                dlStatus = "Mandarin download requested. Come back to this screen to refresh the routing."
            }
            Log.i(LANG_TAG, "triggerModelDownload($MANDARIN) requested")
        } catch (e: Exception) {
            dlStatus = "Mandarin download failed: ${e.message ?: e.javaClass.simpleName}"
            Log.w(LANG_TAG, "triggerModelDownload failed: ${e.javaClass.simpleName}: ${e.message}")
        }
    }

    override fun onDestroy() {
        dlRecognizer?.destroy()
        dlRecognizer = null
        main.removeCallbacks(pairTimeout)
        super.onDestroy()
    }

    private fun associate() {
        val cdm = getSystemService(CompanionDeviceManager::class.java)
        val filter = BluetoothLeDeviceFilter.Builder()
            .setScanFilter(ScanFilter.Builder().setServiceUuid(ParcelUuid(BleProtocol.SERVICE)).build()).build()
        val req = AssociationRequest.Builder().addDeviceFilter(filter).setSingleDevice(true).build()
        val launch = { s: IntentSender -> chooser.launch(IntentSenderRequest.Builder(s).build()) }
        // The system search window can't be closed by the app; we only time out the status text.
        main.removeCallbacks(pairTimeout)
        Log.i(LANG_TAG, "associate() start filter=${BleProtocol.SERVICE}")
        pairStatus = "Searching for badge..."
        main.postDelayed(pairTimeout, PAIR_TIMEOUT_MS)
        val fail = { error: CharSequence? -> pairDone("Pairing failed: ${error ?: "unknown error"}") }
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                cdm.associate(req, mainExecutor, object : CompanionDeviceManager.Callback() {
                    override fun onAssociationPending(s: IntentSender) = launch(s)
                    override fun onAssociationCreated(info: AssociationInfo) {
                        main.removeCallbacks(pairTimeout)
                    }
                    override fun onFailure(error: CharSequence?) = fail(error)
                })
            } else {
                @Suppress("DEPRECATION")
                cdm.associate(req, object : CompanionDeviceManager.Callback() {
                    @Deprecated("API 31-32") override fun onDeviceFound(s: IntentSender) = launch(s)
                    override fun onFailure(error: CharSequence?) = fail(error)
                }, null)
            }
        } catch (e: Exception) {
            fail(e.message)
        }
    }

    private companion object {
        const val PAIR_TIMEOUT_MS = 20_000L
        const val LANG_TAG = "PocketLangs"
        const val MANDARIN = "cmn-Hans-CN"
    }
}

private fun routeLabel(r: Route) = if (r == Route.ON_DEVICE) "On phone" else "Cloud"

@androidx.compose.runtime.Composable
private fun SectionLabel(text: String) {
    Text(text, style = MaterialTheme.typography.titleMedium, color = MaterialTheme.colorScheme.primary,
        modifier = Modifier.padding(top = 12.dp))
    HorizontalDivider()
}
