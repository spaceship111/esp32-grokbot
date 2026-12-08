package dev.pocketgrok.app.lang

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class SttLangRouterTest {
    private val enOnly = SttLangRouter(true, listOf("en-US"))

    @Test fun installedEnglishRunsOnDevice() {
        assertEquals(Route.ON_DEVICE, enOnly.route("en-US"))
        assertEquals(Route.ON_DEVICE, enOnly.route("en"))
        assertEquals("en-US", enOnly.onDeviceTag("en"))
    }

    @Test fun missingLanguagesGoToCloud() {
        for (t in listOf("cmn-Hans-CN", "zh", "zh-CN", "zh-TW", "yue-HK", "yue", "ja-JP")) {
            assertEquals(t, Route.CLOUD, enOnly.route(t))
        }
    }

    @Test fun emptyInstalledListSendsEverythingToCloud() {
        val r = SttLangRouter(true, emptyList())
        assertTrue(SttLangRouter.SHOWN.plus("en").all { r.route(it) == Route.CLOUD })
        assertEquals(Route.CLOUD, r.route(null))
    }

    @Test fun onDeviceUnavailableSendsEverythingToCloud() {
        val r = SttLangRouter(false, listOf("en-US", "cmn-Hans-CN"))
        assertTrue(SttLangRouter.SHOWN.plus("en").all { r.route(it) == Route.CLOUD })
    }

    @Test fun mandarinPackCoversZhTagsButNotCantonese() {
        val r = SttLangRouter(true, listOf("en-US", "cmn-Hans-CN"))
        assertEquals(Route.ON_DEVICE, r.route("cmn-Hans-CN"))
        assertEquals("cmn-Hans-CN", r.onDeviceTag("zh"))
        assertEquals(Route.ON_DEVICE, r.route("zh-CN"))
        assertEquals(Route.CLOUD, r.route("yue-HK"))
    }

    @Test fun exactTagBeatsLanguageMatch() {
        val r = SttLangRouter(true, listOf("en-GB", "en-US"))
        assertEquals("en-US", r.onDeviceTag("en-US"))
        assertEquals("en-GB", r.onDeviceTag("en-GB"))
    }
}
