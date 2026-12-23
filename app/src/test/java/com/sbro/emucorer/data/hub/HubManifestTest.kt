package com.sbro.emucorer.data.hub

import org.junit.Assert.assertEquals
import org.junit.Test

class HubManifestTest {
    @Test fun aManifestWithTheFormerThemeCatalogStillParses() {
        val file = """{"path":"%s","sha256":"00","bytes":1,"contentType":"application/json"}"""
        val manifest = HubRemoteDataSource.json.decodeFromString<HubManifest>(
            """
            {"formatVersion":1,"schemaRevision":1,"releaseId":"r","catalogRevision":7,"generatedAt":"",
             "defaultLocale":"en","supportedLocales":["en"],"localeFallbacks":{},"minimumClientVersionCode":1,
             "counts":{},"indexes":{},"assets":${file.format("catalog/v1/assets.json")},
             "tombstones":${file.format("catalog/v1/tombstones.json")},
             "themes":${file.format("catalog/v1/themes.json")},"store":${file.format("catalog/v1/store.json")}}
            """
        )

        assertEquals(7L, manifest.catalogRevision)
        assertEquals("catalog/v1/store.json", manifest.store?.path)
    }
}
