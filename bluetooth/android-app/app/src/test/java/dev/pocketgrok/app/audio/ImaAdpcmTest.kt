package dev.pocketgrok.app.audio

import dev.pocketgrok.app.ble.BleProtocol
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.PI
import kotlin.math.log10
import kotlin.math.sin

class ImaAdpcmTest {
    @Test fun roundTripSineHasGoodSnr() {
        val n = 16_000
        val pcm = ShortArray(n) { (8000 * sin(2 * PI * 440 * it / 16_000.0)).toInt().toShort() }
        val enc = ImaAdpcm.encode(pcm, 0, n, ImaAdpcm.State(pcm[0].toInt(), 0))
        assertEquals((n + 1) / 2, enc.size)
        val dec = ShortArray(n)
        ImaAdpcm.decode(enc, 0, n, ImaAdpcm.State(pcm[0].toInt(), 0), dec)
        var sig = 0.0; var err = 0.0
        for (i in 200 until n) { sig += pcm[i] * pcm[i].toDouble(); val d = (pcm[i] - dec[i]).toDouble(); err += d * d }
        assertTrue("SNR too low", 10 * log10(sig / err) > 20)
    }

    @Test fun frameRoundTrip() {
        val f = BleProtocol.AudioFrame(BleProtocol.StreamType.PTT, BleProtocol.Flag.START, 7, 3, 4, -12, 5, byteArrayOf(1, 2))
        val p = BleProtocol.parse(BleProtocol.build(f))!!
        assertEquals(7, p.streamId); assertEquals(3, p.seq); assertEquals(-12, p.startPredictor); assertEquals(5, p.startIndex)
        assertEquals(472, BleProtocol.samplesPerFrame(247, start = false))
    }
}
