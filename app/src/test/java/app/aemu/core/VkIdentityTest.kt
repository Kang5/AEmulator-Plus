package app.aemu.core

import org.junit.Assert.*
import org.junit.Test

class VkIdentityTest {
    @Test fun adrenoWithVulkanKeepsItsGlName() {
        val id = VkIdentity.of("Qualcomm", "Adreno (TM) 740")!!
        assertEquals("Adreno (TM) 740", id.name)
        assertEquals(VkIdentity.QUALCOMM, id.vendorId)
        assertEquals(0x43050A01, id.deviceId)
        assertEquals(1, id.deviceType)
        assertEquals("Adreno (TM) 642L", VkIdentity.of("Qualcomm", "Adreno (TM) 642L")!!.name)
    }

    @Test fun adrenoChipIdIsCoreMajorMinorPatch() {
        assertEquals(0x06030001, VkIdentity.of("", "Adreno (TM) 630")!!.deviceId)
        assertEquals(0x06010900, VkIdentity.of("", "Adreno (TM) 619")!!.deviceId)
    }

    @Test fun chipsWithoutVulkanReportThePhonesOwn() {
        for (r in listOf("Adreno (TM) 420", "Adreno (TM) 306", "Adreno", "Mali-T880 MP4", "Mali-400 MP2", "Mali-G", "PowerVR SGX 540", "PowerVR Rogue G6430",
            "NVIDIA Tegra 3 T30L", "NVIDIA Tegra 4", "Mesa DRI Intel(R) Bay Trail", "")) assertNull(r, VkIdentity.of("", r))
    }

    @Test fun maliAndImmortalisLoseTheirCoreCount() {
        val g = VkIdentity.of("ARM", "Mali-G78 MP14")!!
        assertEquals("Mali-G78", g.name); assertEquals(VkIdentity.ARM, g.vendorId)
        assertEquals("Immortalis-G715", VkIdentity.of("ARM", "Immortalis-G715 MC11")!!.name)
        assertEquals("Mali-G1-Ultra", VkIdentity.of("ARM", "Mali-G1-Ultra MC12")!!.name)
    }

    @Test fun xclipseIsUnwrappedFromAngle() {
        val id = VkIdentity.of("Samsung Electronics Co., Ltd.", "ANGLE (Samsung Xclipse 530) on Vulkan 1.3.279")!!
        assertEquals("Samsung Xclipse 530", id.name); assertEquals(VkIdentity.SAMSUNG, id.vendorId)
    }

    @Test fun discreteCardAndTegra() {
        val g = VkIdentity.of("NVIDIA Corporation", "NVIDIA GeForce GTX 1650/PCIe/SSE2")!!
        assertEquals("NVIDIA GeForce GTX 1650", g.name); assertEquals(2, g.deviceType); assertEquals(0x1F82, g.deviceId)
        assertEquals("NVIDIA Tegra X1", VkIdentity.of("", "NVIDIA Tegra X1 T210")!!.name)
    }

    @Test fun everyNameFitsTheVulkanLimit() {
        for (s in SocProfiles.presets) VkIdentity.of(s.gpuVendor, s.gpuRenderer)?.let { assertTrue(s.id, it.name.length in 1..255 && it.name.all { c -> c in ' '..'~' }) }
    }

    @Test fun hwuiUsesVulkanOnlyWithTheBridgeUpAndAnAndroidThatHasIt() {
        assertTrue(VulkanBridge.hwuiVulkan(37, true))
        assertTrue(VulkanBridge.hwuiVulkan(VulkanBridge.MIN_API_HWUI, true))
        assertFalse(VulkanBridge.hwuiVulkan(37, false))
        assertFalse(VulkanBridge.hwuiVulkan(28, true))
        assertFalse(VulkanBridge.hwuiVulkan(24, true))
    }

    @Test fun guestDriverShowsVulkan11FromAndroid9() {
        assertEquals("1.1", VulkanBridge.guestVulkanVersion(37))
        assertEquals("1.1", VulkanBridge.guestVulkanVersion(28))
        assertEquals("1.0", VulkanBridge.guestVulkanVersion(27))
        assertEquals("1.0", VulkanBridge.guestVulkanVersion(24))
        // hwui (Android 10+) always gets a 1.1 driver
        assertTrue(VulkanBridge.guestVulkanVersion(VulkanBridge.MIN_API_HWUI) == "1.1")
    }
}
