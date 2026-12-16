package com.sbro.emucorer.ui.hub

import com.sbro.emucorer.data.hub.HubItem
import com.sbro.emucorer.data.hub.HubKind
import org.junit.Assert.assertEquals
import org.junit.Test

class HubUiStateTest {
    @Test
    fun defaultOrderIsNewestFirstAndStable() {
        val older = item(id = "older", publishedAt = "2025-03-10T09:00:00Z")
        val newerB = item(id = "newer-b", title = "Beta", publishedAt = "2026-06-01T09:00:00Z")
        val newerA = item(id = "newer-a", title = "Alpha", publishedAt = "2026-06-01T09:00:00Z")

        val visible = HubUiState(items = listOf(older, newerB, newerA)).visibleItems

        assertEquals(listOf("newer-a", "newer-b", "older"), visible.map(HubItem::id))
    }

    @Test
    fun historyOrderUsesEventDateInsteadOfCatalogPublicationDate() {
        val launch = item(
            id = "launch",
            kind = HubKind.HISTORY,
            publishedAt = "2026-08-01T09:00:00Z",
            eventDate = "2000-03-04"
        )
        val slim = item(
            id = "slim",
            kind = HubKind.HISTORY,
            publishedAt = "2026-07-01T09:00:00Z",
            eventDate = "2004-11"
        )

        val visible = HubUiState(
            items = listOf(launch, slim),
            section = HubSection.HISTORY
        ).visibleItems

        assertEquals(listOf("slim", "launch"), visible.map(HubItem::id))
    }

    @Test
    fun productAndFeaturedFiltersComposeBeforeSorting() {
        val coreRFeatured = item(
            id = "corer-featured",
            products = listOf("emucorer", "ps1"),
            featured = true
        )
        val coreRRegular = item(id = "corer-regular", products = listOf("emucorer"))
        val coreXFeatured = item(
            id = "corex-featured",
            products = listOf("emucorex", "ps2"),
            featured = true
        )

        val visible = HubUiState(
            items = listOf(coreRRegular, coreXFeatured, coreRFeatured),
            productFilter = HubProductFilter.EMUCORER,
            featuredOnly = true
        ).visibleItems

        assertEquals(listOf("corer-featured"), visible.map(HubItem::id))
    }

    @Test
    fun playStationFilterMatchesPs1ProductIdsOnly() {
        val ps1 = item(id = "ps1", products = listOf("duckstation"))
        val ps2 = item(id = "ps2", products = listOf("emucorex", "ps2"))
        val other = item(id = "other", products = listOf("dolphin", "gamecube"))

        val playStation = HubUiState(
            items = listOf(ps2, other, ps1),
            productFilter = HubProductFilter.PLAYSTATION_1
        ).visibleItems
        val others = HubUiState(
            items = listOf(ps2, other, ps1),
            productFilter = HubProductFilter.OTHER_EMULATORS
        ).visibleItems

        assertEquals(listOf("ps1"), playStation.map(HubItem::id))
        assertEquals(setOf("ps2", "other"), others.map(HubItem::id).toSet())
    }

    @Test
    fun titleOrderIgnoresInputOrder() {
        val visible = HubUiState(
            items = listOf(item("z", "Zulu"), item("a", "Alpha")),
            sortOrder = HubSortOrder.TITLE_ASCENDING
        ).visibleItems

        assertEquals(listOf("a", "z"), visible.map(HubItem::id))
    }

    private fun item(
        id: String,
        title: String = id,
        kind: HubKind = HubKind.NEWS,
        publishedAt: String = "2026-01-01T00:00:00Z",
        eventDate: String? = null,
        products: List<String> = emptyList(),
        featured: Boolean = false
    ) = HubItem(
        id = id,
        kind = kind,
        title = title,
        summary = "Summary for $title",
        publishedAt = publishedAt,
        updatedAt = publishedAt,
        eventDate = eventDate,
        datePrecision = null,
        year = eventDate?.take(4)?.toIntOrNull(),
        categories = emptyList(),
        tags = emptyList(),
        relatedProductIds = products,
        featured = featured,
        priority = 0,
        canonicalUrl = "https://example.invalid/$id",
        sources = emptyList(),
        heroThumbnailUrl = null,
        heroThumbnailSha256 = null,
        heroThumbnailBytes = null,
        heroDisplayUrl = null,
        heroDisplaySha256 = null,
        heroDisplayBytes = null,
        heroOriginalUrl = null,
        heroOriginalSha256 = null,
        heroOriginalBytes = null,
        imageDownloadAllowed = false,
        heroAttribution = null,
        heroSourceUrl = null,
        heroLicenseId = null,
        heroLicenseUrl = null,
        providerId = null,
        channelTitle = null,
        sourceLanguage = null,
        isFavorite = false
    )
}
