package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class CatalogAccessTest {
    @Test
    fun catalogsAreReadDirectlyWithMirrorsAndNoStatically() {
        val cheats = CatalogAccess.cheatCatalogUrls()
        assertEquals(
            listOf(
                "https://raw.githubusercontent.com/sashkinbro/EmuCoreR-Cheat/main/cheats.json",
                "https://github.com/sashkinbro/EmuCoreR-Cheat/raw/main/cheats.json",
                "https://cdn.jsdelivr.net/gh/sashkinbro/EmuCoreR-Cheat@main/cheats.json"
            ),
            cheats
        )
        val textures = CatalogAccess.textureCatalogUrls()
        assertEquals(
            "https://raw.githubusercontent.com/sashkinbro/EmuCoreR-Textures/main/textures.json",
            textures.first()
        )
        (cheats + textures).forEach { url ->
            assertTrue(url, url.startsWith("https://"))
            assertTrue(url, "workers.dev" !in url && "statically" !in url)
        }
    }

    @Test
    fun rawGithubCheatFileGetsMirrorsForPinnedCommit() {
        val url = "https://raw.githubusercontent.com/duckstation/chtdb/aa70de73/cheats/SLPS-01169.cht"
        assertEquals(
            listOf(
                url,
                "https://github.com/duckstation/chtdb/raw/aa70de73/cheats/SLPS-01169.cht",
                "https://cdn.jsdelivr.net/gh/duckstation/chtdb@aa70de73/cheats/SLPS-01169.cht"
            ),
            CatalogAccess.cheatFileUrls(url)
        )
    }

    @Test
    fun otherCheatHostsAreLeftAlone() {
        val url = "https://example.org/cheats/game.cht"
        assertEquals(listOf(url), CatalogAccess.cheatFileUrls(url))
        val shortRaw = "https://raw.githubusercontent.com/owner/repo"
        assertEquals(listOf(shortRaw), CatalogAccess.cheatFileUrls(shortRaw))
    }

    @Test
    fun legacyWorkerUrlsMapBackToGithub() {
        val worker = "https://emucorex-catalog.someone.workers.dev"
        assertEquals(
            "https://github.com/sashkinbro/EmuCoreR-Textures/releases/download/tag-1/pack.zip",
            CatalogAccess.normalizeLegacyUrl("$worker/v1/textures/asset/tag-1/pack.zip")
        )
        assertEquals(
            "https://raw.githubusercontent.com/sashkinbro/EmuCoreR-Cheat/main/cheats/a.cht",
            CatalogAccess.normalizeLegacyUrl("$worker/v1/cheats/file/main/cheats/a.cht")
        )
        assertEquals(
            listOf(
                "https://raw.githubusercontent.com/sashkinbro/EmuCoreR-Cheat/main/cheats/a.cht",
                "https://github.com/sashkinbro/EmuCoreR-Cheat/raw/main/cheats/a.cht",
                "https://cdn.jsdelivr.net/gh/sashkinbro/EmuCoreR-Cheat@main/cheats/a.cht"
            ),
            CatalogAccess.cheatFileUrls("$worker/v1/cheats/file/main/cheats/a.cht")
        )
    }

    @Test
    fun unrelatedUrlsAreNotNormalized() {
        listOf(
            "https://github.com/sashkinbro/EmuCoreR-Textures/releases/download/t/p.zip",
            "https://other.workers.dev/v1/textures/asset/t/p.zip",
            "http://emucorex-catalog.someone.workers.dev/v1/textures/asset/t/p.zip",
            "not a url"
        ).forEach { url -> assertEquals(url, CatalogAccess.normalizeLegacyUrl(url)) }
    }
}
