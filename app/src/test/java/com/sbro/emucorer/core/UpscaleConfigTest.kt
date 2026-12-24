// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Test

class UpscaleConfigTest {
    @Test
    fun theLimitOfTheGpuDecidesUpTo20x() {
        assertEquals(20, maxUpscaleForTextureSize(32768))
        assertEquals(20, maxUpscaleForTextureSize(20480))
        assertEquals(19, maxUpscaleForTextureSize(20479))
        assertEquals(16, maxUpscaleForTextureSize(16384))
        assertEquals(15, maxUpscaleForTextureSize(16383))
        assertEquals(4, maxUpscaleForTextureSize(4096))
        assertEquals(1, maxUpscaleForTextureSize(512))
        assertEquals(16, maxUpscaleForTextureSize(0))
    }

    @Test
    fun theListEndsAtTheLimitOfTheGpu() {
        val options = buildUpscaleOptions("Native", 20)
        assertEquals(20, options.size)
        assertEquals(100 to "Native", options.first())
        assertEquals(2000 to "20x", options.last())
        assertEquals(20f, upscaleKeyToMultiplier(2000))
        assertEquals("16x", buildUpscaleOptions("Native", 16).last().second)
    }
}
