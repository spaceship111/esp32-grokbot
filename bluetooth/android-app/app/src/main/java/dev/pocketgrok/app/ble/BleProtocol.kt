package dev.pocketgrok.app.ble

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

/** Wire protocol v1. Must match bluetooth/firmware-stub/ble_proto.h and DESIGN.md §2.3. */
object BleProtocol {
    const val PROTO = 1
    private fun u(suffix: String) = UUID.fromString("6e70$suffix-7067-4b31-8000-706f636b6574")
    val SERVICE: UUID = u("0001")
    val CTRL_TX: UUID = u("0002")    // notify, badge → phone, JSON lines
    val CTRL_RX: UUID = u("0003")    // write,  phone → badge, JSON lines
    val AUDIO_UP: UUID = u("0004")   // notify, badge → phone, audio frames
    val AUDIO_DOWN: UUID = u("0005") // write-without-response, phone → badge
    val INFO: UUID = u("0006")       // read, JSON
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    const val TARGET_MTU = 247
    const val HEADER = 8
    const val START_EXTRA = 3

    enum class StreamType(val code: Int) { PTT(1), MEETING(2), TTS(3), UNLOCK(4);
        companion object { fun of(c: Int) = entries.firstOrNull { it.code == c } } }

    object Flag { const val START = 1; const val END = 2; const val ABORT = 4 }

    data class AudioFrame(
        val type: StreamType,
        val flags: Int,
        val streamId: Int,
        val seq: Int,
        val nSamples: Int,
        val startPredictor: Int? = null,
        val startIndex: Int? = null,
        val payload: ByteArray,
    ) {
        val isStart get() = flags and Flag.START != 0
        val isEnd get() = flags and Flag.END != 0
    }

    fun parse(b: ByteArray): AudioFrame? {
        if (b.size < HEADER) return null
        val bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
        val type = StreamType.of(b[0].toInt() and 0xff) ?: return null
        val flags = b[1].toInt() and 0xff
        val sid = bb.getShort(2).toInt() and 0xffff
        val seq = bb.getShort(4).toInt() and 0xffff
        val n = bb.getShort(6).toInt() and 0xffff
        var off = HEADER
        var pred: Int? = null
        var idx: Int? = null
        if (flags and Flag.START != 0) {
            if (b.size < HEADER + START_EXTRA) return null
            pred = bb.getShort(off).toInt(); idx = b[off + 2].toInt() and 0xff; off += START_EXTRA
        }
        val payload = b.copyOfRange(off, b.size)
        if (payload.size < (n + 1) / 2) return null
        return AudioFrame(type, flags, sid, seq, n, pred, idx, payload)
    }

    fun build(f: AudioFrame): ByteArray {
        val extra = if (f.isStart) START_EXTRA else 0
        val bb = ByteBuffer.allocate(HEADER + extra + f.payload.size).order(ByteOrder.LITTLE_ENDIAN)
        bb.put(f.type.code.toByte()).put(f.flags.toByte()).putShort(f.streamId.toShort())
            .putShort(f.seq.toShort()).putShort(f.nSamples.toShort())
        if (f.isStart) bb.putShort((f.startPredictor ?: 0).toShort()).put((f.startIndex ?: 0).toByte())
        bb.put(f.payload)
        return bb.array()
    }

    /** Max samples per frame for a negotiated MTU (ATT payload = MTU - 3). */
    fun samplesPerFrame(mtu: Int, start: Boolean): Int =
        ((mtu - 3 - HEADER - if (start) START_EXTRA else 0) * 2).coerceAtLeast(2)
}
