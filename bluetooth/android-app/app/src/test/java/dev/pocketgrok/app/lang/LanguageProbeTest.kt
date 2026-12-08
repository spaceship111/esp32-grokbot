package dev.pocketgrok.app.lang

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class LanguageProbeTest {
    private val installed = listOf("en-GB", "en-US", "zh-CN", "yue-HK", "ko-KR")

    @Test fun exactRegionWins() = assertEquals("en-US", LanguageProbe.bestMatch("en-US", installed))
    @Test fun shortCodesNormalize() {
        assertEquals("en-US", LanguageProbe.bestMatch("en", installed))
        assertEquals("zh-CN", LanguageProbe.bestMatch("zh", installed))
        assertEquals("yue-HK", LanguageProbe.bestMatch("yue", installed))
    }
    @Test fun languageOnlyFallback() = assertEquals("ko-KR", LanguageProbe.bestMatch("ko", installed))
    @Test fun notInstalledReturnsNullForCloudFallback() {
        assertNull(LanguageProbe.bestMatch("ja", installed))
        assertNull(LanguageProbe.bestMatch(null, installed))
        assertNull(LanguageProbe.bestMatch("en", emptyList()))
    }
}
