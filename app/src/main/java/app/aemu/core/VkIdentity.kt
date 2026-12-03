package app.aemu.core

/**
 * Added for AEmulator Plus (2026-12-01): who the Vulkan bridge says the GPU is. The OpenGL bridge already shows the guest the GL_VENDOR / GL_RENDERER of the chip the VM
 * reports ([SocSpec.gpuVendor] / [SocSpec.gpuRenderer]); this does the same for Vulkan: deviceName, vendorID, deviceID, driverVersion and deviceType of
 * VkPhysicalDeviceProperties come from the chip, not from the phone. Only the identity changes (limits, features, memory and the API version stay the phone's: its GPU
 * does the work).
 *
 * A chip whose GPU has no Vulkan driver (Adreno before 500, Mali-T / Mali-4xx, PowerVR SGX and Series 6, Tegra 2-4, Intel Atom graphics ...) has no Vulkan identity:
 * [of] returns null and the guest sees the phone's own data - the same rule as ro.hardware.vulkan in [SocProfiles].
 *
 * What is solid and what is not: the vendor IDs are the registered ones (Qualcomm 0x5143, ARM 0x13B5, Imagination 0x1010, NVIDIA 0x10DE, Samsung 0x144D) and the
 * names are the ones the vendors' Vulkan drivers print. The device IDs are best effort: Adreno's is the GPU's chip id (core.major.minor.patch, one byte each; the
 * patch byte of the few chips remembered below, 0 for the others), Mali's is the product code shifted left by 16, Xclipse's and Tegra's a small model number, PowerVR's a hash of the name. They are
 * plausible values, not dumps from real phones; the GTX 1650's PCI id (0x1f82) is the one already in the x86 preset. driverVersion is left to the phone (0)
 * except for Adreno, whose 512.x driver numbering is the same on every phone.
 */
data class VkIdentity(val vendorId: Int, val deviceId: Int, val driverVersion: Int, val deviceType: Int, val name: String) {
    companion object {
        const val QUALCOMM = 0x5143
        const val ARM = 0x13B5
        const val IMAGINATION = 0x1010
        const val NVIDIA = 0x10DE
        const val SAMSUNG = 0x144D
        private const val INTEGRATED = 1
        private const val DISCRETE = 2

        private fun version(major: Int, minor: Int, patch: Int) = (major shl 22) or (minor shl 12) or patch

        /** the GL_RENDERER text without ANGLE's wrapper: "ANGLE (Samsung Xclipse 530) on Vulkan 1.3.279" -> "Samsung Xclipse 530" */
        private fun unwrap(renderer: String): String {
            val m = Regex("""^ANGLE \((.*)\) on Vulkan.*$""").find(renderer.trim())
            return (m?.groupValues?.get(1) ?: renderer).trim()
        }

        /** patch byte of the Adreno chip ids that are remembered (what the kernel's kgsl calls the chip id: 6.3.0.1 for the 630) */
        private val ADRENO_PATCH = mapOf(530 to 2, 540 to 1, 630 to 1, 640 to 1, 650 to 2, 660 to 1, 730 to 1)
        private fun adrenoId(n: Int): Int = when (n) {
            740 -> 0x43050A01
            750 -> 0x43051401
            else -> ((n / 100) shl 24) or (((n / 10) % 10) shl 16) or ((n % 10) shl 8) or (ADRENO_PATCH[n] ?: 0)
        }

        /** Mali / Immortalis product codes (the GPU id's upper half) of the chips remembered; others: Valhall/Bifrost by number */
        private val MALI_PRODUCT = mapOf(71 to 0x6000, 72 to 0x6001, 51 to 0x7000, 76 to 0x7001, 52 to 0x7002, 31 to 0x7003, 77 to 0x9000, 57 to 0x9001, 78 to 0x9002, 68 to 0x9004,
            710 to 0xA002, 610 to 0xA007, 510 to 0xA003, 310 to 0xA004)

        /**
         * The Vulkan identity of a GPU that has Vulkan, from the chip's GL strings; null when the chip is too old for Vulkan or the GPU is not known
         * (the phone's own identity is then reported).
         */
        fun of(gpuVendor: String, gpuRenderer: String): VkIdentity? {
            if (gpuRenderer.isBlank()) return null
            val r = unwrap(gpuRenderer)
            Regex("""Adreno \(TM\) (\d+)""").find(r)?.let { m ->
                val n = m.groupValues[1].toInt()
                return if (n >= 500) VkIdentity(QUALCOMM, adrenoId(n), version(512, 615, 0), INTEGRATED, "Adreno (TM) ${m.groupValues[1]}${r.substring(m.range.last + 1).takeWhile { it.isLetter() }}") else null
            }
            Regex("""(Mali|Immortalis)-G(\d+)(-[A-Za-z]+)?""").find(r)?.let { m ->
                val n = m.groupValues[2].toInt()
                val product = MALI_PRODUCT[n] ?: (0xB000 + n)
                // (the Vulkan driver prints the name without the core count: "Mali-G78", "Immortalis-G715")
                return VkIdentity(ARM, product shl 16, 0, INTEGRATED, "${m.groupValues[1]}-G${m.groupValues[2]}${m.groupValues[3]}")
            }
            Regex("""Xclipse (\d+)""").find(r)?.let { m ->
                return VkIdentity(SAMSUNG, m.groupValues[1].toInt(), 0, INTEGRATED, "Samsung Xclipse ${m.groupValues[1]}")
            }
            if (r.startsWith("PowerVR")) {
                val vk = Regex("""\b(GE8|GM9|GT7|BX[MSE]-|CXT|DXT|AXE)""").containsMatchIn(r)     // Rogue 8 / 9 / 7XT Plus and the B / C / D series; SGX and Series 6 have no Vulkan
                if (!vk) return null
                return VkIdentity(IMAGINATION, r.hashCode() and 0x7FFFFFFF, 0, INTEGRATED, r.take(255))      // (a stable number per model name)
            }
            if (r.contains("GeForce")) {
                return VkIdentity(NVIDIA, 0x1F82, 0, DISCRETE, r.substringBefore("/PCIe").trim())
            }
            if (r.startsWith("NVIDIA Tegra")) {
                val vk = Regex("""Tegra (K1|X1|X2|Xavier|Orin)""").containsMatchIn(r)            // Tegra 2, 3 and 4 have none
                return if (vk) VkIdentity(NVIDIA, if (r.contains("X1")) 0x21 else 0x13, 0, INTEGRATED, "NVIDIA Tegra ${Regex("""Tegra (\w+)""").find(r)!!.groupValues[1]}") else null
            }
            return null
        }
    }
}
