package app.aemu.core

import org.junit.Assert.*
import org.junit.Test

/** Added for AEmulator Plus (2026-12-03): which Vulkan driver widths a tree gets - 64-bit from Android 7.0, the 32-bit ones from Android 8.0 only */
class VulkanBridgeBitsTest {
    @Test fun apiLevelsOfTheTwoWidths() {
        assertEquals(26, VulkanBridge.MIN_API_32)
        assertTrue(VulkanBridge.MIN_API_32 > VulkanBridge.MIN_API)
    }

    @Test fun sevenPointXGetsTheSixtyFourBitDriverOnly() {
        assertEquals(listOf(64), VulkanBridge.bitsFor(24, lib64 = true, lib32 = true))
        assertEquals(listOf(64), VulkanBridge.bitsFor(25, lib64 = true, lib32 = true))
        assertEquals(emptyList<Int>(), VulkanBridge.bitsFor(25, lib64 = false, lib32 = true))
    }

    @Test fun eightPointZeroAndNewerGetsBothWhereTheTreeHasBothSides() {
        assertEquals(listOf(64, 32), VulkanBridge.bitsFor(26, lib64 = true, lib32 = true))
        assertEquals(listOf(64, 32), VulkanBridge.bitsFor(37, lib64 = true, lib32 = true))
        assertEquals(listOf(32), VulkanBridge.bitsFor(26, lib64 = false, lib32 = true))
        assertEquals(listOf(64), VulkanBridge.bitsFor(30, lib64 = true, lib32 = false))
    }

    @Test fun noSideNoDriverAndBelowSevenNone() {
        assertEquals(emptyList<Int>(), VulkanBridge.bitsFor(30, lib64 = false, lib32 = false))
        assertEquals(emptyList<Int>(), VulkanBridge.bitsFor(23, lib64 = true, lib32 = true))
    }
}
