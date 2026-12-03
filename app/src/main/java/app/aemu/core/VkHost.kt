package app.aemu.core

/**
 * The Vulkan side of the open GPU bridge (native/vkbridge/host.c, libaemuvk.so): the guest's Vulkan driver (vulkan.default.so, the
 * HAL module of its Android loader) connects to the socket, one connection per process, and its commands are played on the phone's
 * own libvulkan. Like [GlHost], and with the same way of saying why not.
 */
object VkHost {
    /** why libaemuvk.so did not load (blank when it did) */
    @Volatile var loadError: String = ""
        private set
    private val ok: Boolean = try { System.loadLibrary("aemuvk"); true } catch (t: Throwable) { loadError = t.toString(); false }

    /** True when libaemuvk.so is loaded in this process */
    val loaded: Boolean get() = ok

    /** "ok" or why not (no Vulkan on the phone, a socket that cannot be made, a library that does not load) */
    fun start(socket: String): String = if (ok) runCatching { nativeStart(socket) }.getOrElse { it.toString() } else "libaemuvk.so does not load: ${loadError.ifBlank { "unknown error" }}"
    fun stop() { if (ok) runCatching { nativeStop() } }

    /**
     * What the guest is told the GPU is (see [VkIdentity]); null = the phone's own. Set before [start]. Returns false when libaemuvk.so predates it
     * (rebuild it: sh native/vkbridge/build-host-zig.sh).
     */
    fun identity(id: VkIdentity?): Boolean = ok && runCatching {
        if (id == null) nativeIdentity(0, 0, 0, 0, "") else nativeIdentity(id.vendorId, id.deviceId, id.driverVersion, id.deviceType, id.name)
        true
    }.getOrDefault(false)

    @JvmStatic private external fun nativeStart(socket: String): String
    @JvmStatic private external fun nativeStop()
    @JvmStatic private external fun nativeIdentity(vendorId: Int, deviceId: Int, driverVersion: Int, deviceType: Int, name: String)
}
