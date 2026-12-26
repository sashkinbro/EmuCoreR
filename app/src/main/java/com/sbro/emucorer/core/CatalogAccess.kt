// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import java.net.URI

/**
 * Where the cheat and texture catalogs live.
 *
 * Both repositories are public, so the app reads them straight from GitHub and
 * falls back to mirrors when GitHub is slow or blocked. Older builds went
 * through a Cloudflare worker; [normalizeLegacyUrl] turns any URL saved by
 * those builds (a paused texture download) back into the direct one.
 */
object CatalogAccess {
    private const val OWNER = "sashkinbro"
    private const val CHEAT_REPO = "EmuCoreR-Cheat"
    private const val TEXTURE_REPO = "EmuCoreR-Textures"
    private const val BRANCH = "main"

    private const val RAW_HOST = "https://raw.githubusercontent.com/"
    private const val RAW_HOST_PREFIX = "$RAW_HOST$OWNER/"
    private const val CHEAT_REPO_PREFIX = "$RAW_HOST_PREFIX$CHEAT_REPO/"
    private const val TEXTURE_RELEASE_PREFIX =
        "https://github.com/$OWNER/$TEXTURE_REPO/releases/download/"

    private const val LEGACY_WORKER_HOST_PREFIX = "emucorex-catalog."
    private const val LEGACY_WORKER_HOST_SUFFIX = ".workers.dev"
    private const val LEGACY_CHEAT_FILE_PATH = "/v1/cheats/file/"
    private const val LEGACY_TEXTURE_ASSET_PATH = "/v1/textures/asset/"

    fun textureCatalogUrls(): List<String> = repoFileMirrors(TEXTURE_REPO, "textures.json")

    fun cheatCatalogUrls(): List<String> = repoFileMirrors(CHEAT_REPO, "cheats.json")

    /**
     * The URLs to try, in order, for one file of a public repository: GitHub's
     * raw host, then github.com's own raw route, then jsDelivr. Statically is
     * left out on purpose: it truncates large files such as the cheat catalog.
     */
    private fun repoFileMirrors(repo: String, path: String): List<String> = listOf(
        "$RAW_HOST_PREFIX$repo/$BRANCH/$path",
        "https://github.com/$OWNER/$repo/raw/$BRANCH/$path",
        "https://cdn.jsdelivr.net/gh/$OWNER/$repo@$BRANCH/$path"
    )

    /**
     * Mirrors for a cheat file referenced by the catalog. Most entries point at
     * raw.githubusercontent.com (our repository or a pinned commit of a public
     * cheat database); those get github.com's raw route and jsDelivr as
     * fallbacks. Any other URL is returned as it is.
     */
    fun cheatFileUrls(url: String): List<String> {
        val direct = normalizeLegacyUrl(url)
        if (!direct.startsWith(RAW_HOST)) return listOf(direct)
        val segments = direct.removePrefix(RAW_HOST).split('/', limit = 4)
        if (segments.size < 4 || segments.any(String::isEmpty)) return listOf(direct)
        val (owner, repo, ref, path) = segments
        return listOf(
            direct,
            "https://github.com/$owner/$repo/raw/$ref/$path",
            "https://cdn.jsdelivr.net/gh/$owner/$repo@$ref/$path"
        )
    }

    /** Maps a URL of the retired catalog worker back to its GitHub source. */
    fun normalizeLegacyUrl(url: String): String {
        val uri = runCatching { URI(url) }.getOrNull() ?: return url
        val host = uri.host?.lowercase() ?: return url
        if (!uri.scheme.equals("https", ignoreCase = true) ||
            !host.startsWith(LEGACY_WORKER_HOST_PREFIX) ||
            !host.endsWith(LEGACY_WORKER_HOST_SUFFIX)
        ) {
            return url
        }
        val path = uri.rawPath ?: return url
        return when {
            path.startsWith(LEGACY_CHEAT_FILE_PATH) ->
                CHEAT_REPO_PREFIX + path.removePrefix(LEGACY_CHEAT_FILE_PATH)
            path.startsWith(LEGACY_TEXTURE_ASSET_PATH) ->
                TEXTURE_RELEASE_PREFIX + path.removePrefix(LEGACY_TEXTURE_ASSET_PATH)
            else -> url
        }
    }
}
