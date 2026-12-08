package dev.pocketgrok.app.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.BluetoothProfile
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Log
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONObject
import java.util.UUID

/**
 * GATT client for the badge. meeting22: byte-level UTF-8 line assembly, INFO read
 * before READY, GATT 133 retry, bond logging. Logs go to PocketLangs (the tag the
 * phone capture actually reads).
 */
@SuppressLint("MissingPermission")
class BadgeBleClient(private val ctx: Context) {
    enum class Link { DISCONNECTED, CONNECTING, READY }

    private val _link = MutableStateFlow(Link.DISCONNECTED)
    val link: StateFlow<Link> = _link
    private val _ctrl = MutableSharedFlow<JSONObject>(extraBufferCapacity = 64)
    val ctrl: SharedFlow<JSONObject> = _ctrl
    private val _audio = MutableSharedFlow<BleProtocol.AudioFrame>(extraBufferCapacity = 512)
    val audio: SharedFlow<BleProtocol.AudioFrame> = _audio

    private var gatt: BluetoothGatt? = null
    private var device: BluetoothDevice? = null
    var mtu = 23; private set
    var infoJson: String? = null; private set
    private val lineBytes = ArrayList<Byte>(512)
    private val pendingCccd = ArrayDeque<BluetoothGattCharacteristic>()
    private var readingInfo = false
    private var retryCount = 0
    private val main = Handler(Looper.getMainLooper())
    @Volatile private var closed = false

    // meeting24: one GATT write in flight at a time. Each write waits for onCharacteristicWrite
    // (Android also reports write-without-response once the stack accepted it), and BUSY is retried,
    // so long TTS streams are paced by the link instead of silently dropping frames.
    private class WriteOp(val uuid: UUID?, val value: ByteArray, val withResponse: Boolean,
                          val done: CompletableDeferred<Boolean>? = null)
    private val writeQ = Channel<WriteOp>(Channel.UNLIMITED)
    private val io = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    @Volatile private var inflight: CompletableDeferred<Int>? = null
    @Volatile var writeFailures = 0; private set

    init {
        io.launch {
            for (op in writeQ) {
                if (op.uuid == null) { op.done?.complete(true); continue }   // flush marker
                val ok = doWrite(op)
                if (!ok) writeFailures++
                op.done?.complete(ok)
            }
        }
    }

    private suspend fun doWrite(op: WriteOp): Boolean {
        repeat(200) {
            val g = gatt ?: return false
            val ch = g.getService(BleProtocol.SERVICE)?.getCharacteristic(op.uuid) ?: return false
            val type = if (op.withResponse) BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            else BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
            val cb = CompletableDeferred<Int>()
            inflight = cb
            val started = try {
                if (Build.VERSION.SDK_INT >= 33) {
                    g.writeCharacteristic(ch, op.value, type) == BluetoothStatusCodes.SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    run { ch.writeType = type; ch.value = op.value; g.writeCharacteristic(ch) }
                }
            } catch (e: Exception) { pl("write exc ${e.javaClass.simpleName}"); false }
            if (!started) { inflight = null; delay(5); return@repeat }   // BUSY: stack queue full, retry
            val st = withTimeoutOrNull(if (op.withResponse) 3_000L else 1_000L) { cb.await() }
            inflight = null
            return st == null || st == BluetoothGatt.GATT_SUCCESS   // timeout on write-NR: assume sent
        }
        pl("write gave up after BUSY retries uuid=${op.uuid}")
        return false
    }

    /** Suspends until everything queued before this call has been written. */
    suspend fun flush(): Boolean {
        val d = CompletableDeferred<Boolean>()
        writeQ.trySend(WriteOp(null, ByteArray(0), false, d))
        return d.await()
    }

    fun connect(device: BluetoothDevice) {
        this.device = device
        closed = false
        retryCount = 0
        _link.value = Link.CONNECTING
        pl("connect request addr=${device.address} bond=${bondName(device.bondState)} type=${device.type}")
        registerBondReceiver()
        openGatt(device, autoConnect = true)
    }

    private fun openGatt(device: BluetoothDevice, autoConnect: Boolean) {
        try {
            gatt?.close()
        } catch (_: Exception) {
        }
        gatt = null
        mtu = 23
        lineBytes.clear()
        pendingCccd.clear()
        readingInfo = false
        infoJson = null
        // autoConnect=true: OS reconnects whenever the bonded badge advertises again.
        gatt = device.connectGatt(ctx, autoConnect, cb, BluetoothDevice.TRANSPORT_LE, BluetoothDevice.PHY_LE_2M_MASK)
        pl("connectGatt autoConnect=$autoConnect gatt=${gatt != null}")
    }

    fun close() {
        closed = true
        main.removeCallbacksAndMessages(null)
        try {
            ctx.unregisterReceiver(bondReceiver)
        } catch (_: Exception) {
        }
        try {
            gatt?.close()
        } catch (_: Exception) {
        }
        gatt = null
        _link.value = Link.DISCONNECTED
        pl("client closed")
    }

    /** Streaming: ~11-15 ms interval. Idle: balanced. */
    fun setStreaming(on: Boolean) {
        gatt?.requestConnectionPriority(
            if (on) BluetoothGatt.CONNECTION_PRIORITY_HIGH else BluetoothGatt.CONNECTION_PRIORITY_BALANCED,
        )
    }

    fun sendCtrl(msg: JSONObject): Boolean {
        val bytes = (msg.toString() + "\n").toByteArray(Charsets.UTF_8)
        val chunk = (mtu - 3).coerceAtLeast(20)
        var ok = true
        var i = 0
        while (i < bytes.size) {
            ok = ok && write(BleProtocol.CTRL_RX, bytes.copyOfRange(i, minOf(bytes.size, i + chunk)), withResponse = true)
            i += chunk
        }
        return ok
    }

    fun sendAudio(frame: BleProtocol.AudioFrame): Boolean =
        write(BleProtocol.AUDIO_DOWN, BleProtocol.build(frame), withResponse = false)

    private fun write(uuid: UUID, value: ByteArray, withResponse: Boolean): Boolean {
        if (gatt == null) return false
        return writeQ.trySend(WriteOp(uuid, value, withResponse)).isSuccess
    }

    private fun enableNextNotify(g: BluetoothGatt) {
        val ch = pendingCccd.removeFirstOrNull() ?: run {
            // CCCDs done - read INFO before declaring READY (meeting22).
            val info = g.getService(BleProtocol.SERVICE)?.getCharacteristic(BleProtocol.INFO)
            if (info == null) {
                pl("INFO characteristic missing; not marking READY")
                return
            }
            readingInfo = true
            val ok = g.readCharacteristic(info)
            pl("read INFO started ok=$ok")
            if (!ok) {
                readingInfo = false
                pl("INFO read failed to start")
            }
            return
        }
        g.setCharacteristicNotification(ch, true)
        val d = ch.getDescriptor(BleProtocol.CCCD) ?: run {
            pl("CCCD missing on ${ch.uuid}")
            return enableNextNotify(g)
        }
        val v = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        val ok = if (Build.VERSION.SDK_INT >= 33) {
            g.writeDescriptor(d, v) == BluetoothStatusCodes.SUCCESS
        } else {
            @Suppress("DEPRECATION")
            run { d.value = v; g.writeDescriptor(d) }
        }
        pl("enable notify ${ch.uuid} write=$ok")
    }

    /** Assemble complete newline-delimited JSON lines from raw GATT bytes (UTF-8). */
    private fun onCtrlBytes(b: ByteArray) {
        for (byte in b) {
            if (byte == '\n'.code.toByte() || byte == '\r'.code.toByte()) {
                if (lineBytes.isNotEmpty()) {
                    val raw = ByteArray(lineBytes.size)
                    for (i in lineBytes.indices) raw[i] = lineBytes[i]
                    lineBytes.clear()
                    val line = String(raw, Charsets.UTF_8)
                    runCatching { JSONObject(line) }.onSuccess { _ctrl.tryEmit(it) }
                        .onFailure { pl("bad ctrl line: ${line.take(80)}") }
                }
            } else {
                lineBytes.add(byte)
                if (lineBytes.size > 8192) {
                    pl("ctrl line overflow, reset")
                    lineBytes.clear()
                }
            }
        }
    }

    private val mtuFallback = Runnable {
        val g = gatt ?: return@Runnable
        pl("mtu callback missing, discovering services at mtu=$mtu")
        g.discoverServices()
    }

    private fun retryConnect(why: String, delayMs: Long = 800) {
        if (closed) return
        val d = device ?: return
        retryCount++
        pl("retry #$retryCount after $why in ${delayMs}ms")
        _link.value = Link.CONNECTING
        main.postDelayed({
            if (closed) return@postDelayed
            try {
                gatt?.close()
            } catch (_: Exception) {
            }
            gatt = null
            // First retries are direct (autoConnect=false); later ones let the OS help.
            openGatt(d, autoConnect = retryCount >= 3)
        }, delayMs)
    }

    private val cb = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            val st = when (newState) {
                BluetoothProfile.STATE_CONNECTED -> "CONNECTED"
                BluetoothProfile.STATE_DISCONNECTED -> "DISCONNECTED"
                BluetoothProfile.STATE_CONNECTING -> "CONNECTING"
                BluetoothProfile.STATE_DISCONNECTING -> "DISCONNECTING"
                else -> "STATE_$newState"
            }
            pl("conn state=$st status=$status bond=${bondName(g.device?.bondState)}")
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    pl("connected with non-success status=$status")
                }
                retryCount = 0
                _link.value = Link.CONNECTING
                val d = g.device
                if (d != null && d.bondState == BluetoothDevice.BOND_NONE) {
                    val asked = d.createBond()
                    pl("createBond requested ok=$asked")
                }
                g.setPreferredPhy(BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_OPTION_NO_PREFERRED)
                val mtuOk = g.requestMtu(BleProtocol.TARGET_MTU)
                pl("requestMtu ${BleProtocol.TARGET_MTU} ok=$mtuOk")
                main.removeCallbacks(mtuFallback)
                main.postDelayed(mtuFallback, 1500)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                mtu = 23
                lineBytes.clear()
                readingInfo = false
                _link.value = Link.CONNECTING
                // 133 = GATT_ERROR, common on Android when the peer reboots or the cache is stale.
                if (!closed && (status == 133 || status == 147 || status == 8 || status == 22)) {
                    try {
                        g.close()
                    } catch (_: Exception) {
                    }
                    if (gatt === g) gatt = null
                    retryConnect("gatt status $status")
                } else {
                    pl("disconnected status=$status; autoConnect keeps trying")
                }
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, newMtu: Int, status: Int) {
            main.removeCallbacks(mtuFallback)
            mtu = newMtu
            pl("mtu=$newMtu status=$status")
            val ok = g.discoverServices()
            pl("discoverServices started ok=$ok")
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            pl("services discovered status=$status count=${g.services?.size ?: -1}")
            val s = g.getService(BleProtocol.SERVICE) ?: run {
                pl("pocket service ${BleProtocol.SERVICE} MISSING")
                return
            }
            val found = s.characteristics?.map { it.uuid.toString() } ?: emptyList()
            pl("service chars=$found")
            pendingCccd.clear()
            listOf(BleProtocol.CTRL_TX, BleProtocol.AUDIO_UP).mapNotNullTo(pendingCccd) { s.getCharacteristic(it) }
            if (pendingCccd.isEmpty()) {
                pl("CTRL_TX/AUDIO_UP missing")
            }
            enableNextNotify(g)
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
            inflight?.complete(status)
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            pl("descriptor write ${d.uuid} status=$status")
            enableNextNotify(g)
        }

        override fun onCharacteristicRead(g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray, status: Int) {
            if (ch.uuid == BleProtocol.INFO) {
                readingInfo = false
                infoJson = String(value, Charsets.UTF_8)
                pl("INFO read status=$status bytes=${value.size} json=${infoJson}")
                if (status == BluetoothGatt.GATT_SUCCESS) {
                    _link.value = Link.READY
                    pl("READY (INFO ok)")
                } else {
                    pl("INFO read failed status=$status; not marking READY")
                }
            }
        }

        @Deprecated("API < 33 path")
        override fun onCharacteristicRead(g: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
            @Suppress("DEPRECATION")
            onCharacteristicRead(g, ch, ch.value ?: ByteArray(0), status)
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray) {
            when (ch.uuid) {
                BleProtocol.CTRL_TX -> onCtrlBytes(value)
                BleProtocol.AUDIO_UP -> BleProtocol.parse(value)?.let { _audio.tryEmit(it) }
            }
        }

        @Deprecated("API < 33 path")
        override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION")
            onCharacteristicChanged(g, ch, ch.value ?: return)
        }
    }

    private var bondReceiverRegistered = false
    private val bondReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action != BluetoothDevice.ACTION_BOND_STATE_CHANGED) return
            val d = if (Build.VERSION.SDK_INT >= 33) {
                intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
            } else {
                @Suppress("DEPRECATION")
                intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
            }
            if (device != null && d != null && !d.address.equals(device?.address, ignoreCase = true)) return
            val ns = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, -1)
            val prev = intent.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, -1)
            pl("bond ${bondName(prev)} -> ${bondName(ns)} addr=${d?.address}")
        }
    }

    private fun registerBondReceiver() {
        if (bondReceiverRegistered) return
        val f = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                ctx.registerReceiver(bondReceiver, f, Context.RECEIVER_NOT_EXPORTED)
            } else {
                ctx.registerReceiver(bondReceiver, f)
            }
            bondReceiverRegistered = true
        } catch (e: Exception) {
            pl("bond receiver failed: ${e.javaClass.simpleName}: ${e.message}")
        }
    }

    companion object {
        private const val TAG = "PocketLangs"
        private fun pl(msg: String) = Log.i(TAG, "BLE $msg")
        private fun bondName(s: Int?) = when (s) {
            BluetoothDevice.BOND_NONE -> "NONE"
            BluetoothDevice.BOND_BONDING -> "BONDING"
            BluetoothDevice.BOND_BONDED -> "BONDED"
            else -> "BOND_$s"
        }
    }
}
