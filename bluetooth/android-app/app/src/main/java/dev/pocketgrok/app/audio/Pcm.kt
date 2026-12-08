package dev.pocketgrok.app.audio

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

object Pcm {
    const val RATE = 16_000

    /** 16-bit mono WAV, same layout the badge and Worker use (44-byte header). */
    fun toWav(pcm: ShortArray, rate: Int = RATE): ByteArray {
        val data = pcm.size * 2
        val bb = ByteBuffer.allocate(44 + data).order(ByteOrder.LITTLE_ENDIAN)
        bb.put("RIFF".toByteArray()).putInt(36 + data).put("WAVE".toByteArray())
        bb.put("fmt ".toByteArray()).putInt(16).putShort(1).putShort(1).putInt(rate).putInt(rate * 2)
            .putShort(2).putShort(16)
        bb.put("data".toByteArray()).putInt(data)
        for (s in pcm) bb.putShort(s)
        return bb.array()
    }

    /** Minimal WAV reader (16-bit PCM, mono or stereo → mono). Returns samples + rate. */
    fun fromWav(wav: ByteArray): Pair<ShortArray, Int> {
        val bb = ByteBuffer.wrap(wav).order(ByteOrder.LITTLE_ENDIAN)
        var pos = 12
        var rate = RATE
        var channels = 1
        while (pos + 8 <= wav.size) {
            val id = String(wav, pos, 4)
            val len = bb.getInt(pos + 4)
            if (id == "fmt ") {
                channels = bb.getShort(pos + 10).toInt()
                rate = bb.getInt(pos + 12)
            } else if (id == "data") {
                val n = minOf(len, wav.size - pos - 8) / (2 * channels)
                val out = ShortArray(n)
                for (i in 0 until n) out[i] = bb.getShort(pos + 8 + i * 2 * channels)
                return out to rate
            }
            pos += 8 + len + (len and 1)
        }
        return ShortArray(0) to rate
    }

    /** Linear resampler; good enough for speech going to a small speaker. */
    fun resample(src: ShortArray, from: Int, to: Int = RATE): ShortArray {
        if (from == to || src.isEmpty()) return src
        val n = (src.size.toLong() * to / from).toInt()
        val out = ShortArray(n)
        val ratio = from.toDouble() / to
        for (i in 0 until n) {
            val x = i * ratio
            val i0 = x.toInt().coerceAtMost(src.size - 1)
            val i1 = (i0 + 1).coerceAtMost(src.size - 1)
            val f = x - i0
            out[i] = (src[i0] * (1 - f) + src[i1] * f).toInt().toShort()
        }
        return out
    }

    class Accumulator {
        private val buf = ByteArrayOutputStream()
        fun add(s: ShortArray, n: Int = s.size) {
            for (i in 0 until n) { buf.write(s[i].toInt() and 0xff); buf.write((s[i].toInt() shr 8) and 0xff) }
        }
        fun samples(): ShortArray {
            val b = buf.toByteArray()
            val bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
            return ShortArray(b.size / 2) { bb.getShort(it * 2) }
        }
        fun reset() = buf.reset()
    }
}
