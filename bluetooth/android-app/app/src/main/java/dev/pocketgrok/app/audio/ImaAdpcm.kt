package dev.pocketgrok.app.audio

/**
 * IMA ADPCM, bit-exact with the badge encoder (firmware/m13/ima.h) and the Worker decoder (wav.ts imaToWav):
 * 4-bit codes, low nibble first. State is carried across BLE frames; START frames carry predictor + index.
 */
object ImaAdpcm {
    val STEP = intArrayOf(
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
        130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
        1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
        7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
    )
    val INDEX = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)

    class State(var predictor: Int = 0, var index: Int = 0)

    /** Decode [nSamples] samples from [src] starting at [offset]. */
    fun decode(src: ByteArray, offset: Int, nSamples: Int, st: State, out: ShortArray, outOffset: Int = 0) {
        var pred = st.predictor
        var idx = st.index
        for (i in 0 until nSamples) {
            val b = src[offset + (i shr 1)].toInt() and 0xff
            val code = if (i and 1 == 1) b shr 4 else b and 0x0f
            val step = STEP[idx]
            var diff = step shr 3
            if (code and 4 != 0) diff += step
            if (code and 2 != 0) diff += step shr 1
            if (code and 1 != 0) diff += step shr 2
            pred += if (code and 8 != 0) -diff else diff
            pred = pred.coerceIn(-32768, 32767)
            idx = (idx + INDEX[code]).coerceIn(0, 88)
            out[outOffset + i] = pred.toShort()
        }
        st.predictor = pred
        st.index = idx
    }

    /** Encode [n] samples. Returns (n+1)/2 bytes. Mirrors imaEncode() in ima.h. */
    fun encode(pcm: ShortArray, offset: Int, n: Int, st: State): ByteArray {
        val out = ByteArray((n + 1) / 2)
        var pred = st.predictor
        var idx = st.index
        for (i in 0 until n) {
            var step = STEP[idx]
            var diff = pcm[offset + i] - pred
            var code = 0
            if (diff < 0) { code = 8; diff = -diff }
            var vq = step shr 3
            if (diff >= step) { code = code or 4; diff -= step; vq += step }
            step = step shr 1
            if (diff >= step) { code = code or 2; diff -= step; vq += step }
            step = step shr 1
            if (diff >= step) { code = code or 1; vq += step }
            pred += if (code and 8 != 0) -vq else vq
            pred = pred.coerceIn(-32768, 32767)
            idx = (idx + INDEX[code]).coerceIn(0, 88)
            val j = i shr 1
            out[j] = if (i and 1 == 1) (out[j].toInt() or (code shl 4)).toByte() else (out[j].toInt() or code).toByte()
        }
        st.predictor = pred
        st.index = idx
        return out
    }
}
