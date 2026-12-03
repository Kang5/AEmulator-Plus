package app.aemu.core

import java.io.File

/**
 * Added for AEmulator Plus (2026-11-30). Windows 10 Mobile "Project A" (ArcadiaArm / AoW, Android 4.4.4): its graphics stack is not
 * replaced by the engine's open bridge but kept: libEGL_hyperv.so, libGLESv1_CM_hyperv.so, libGLESv2_hyperv.so, gralloc.hyperv.so and
 * hwcomposer.hyperv.so all talk to libOpenglSystemCommonHyperv.so (HostConnection), whose "GLRender" channel the guest shim answers
 * (native/guestshim/adss_gl*.h, docs/project-a-gpu.md) and forwards to the same host renderer as the open bridge (/dev/socket/aemu_gl).
 * The firmware's own composer is a stub (set() does nothing); the frame reaches fb0 through the shim's rcConsumeGraphicBuffer.
 */
object HyperVGraphics {
    /** the firmware's own Hyper-V files that stay in the tree (and come back from system/.aemu-parked when an earlier start set them aside) */
    val KEPT = listOf(
        "system/lib/hw/hwcomposer.hyperv.so", "system/lib/hw/gralloc.hyperv.so",
        "system/lib/egl/libEGL_hyperv.so", "system/lib/egl/libGLESv1_CM_hyperv.so", "system/lib/egl/libGLESv2_hyperv.so")

    private fun has(root: File, rel: String) =
        File(root, rel).isFile || File(root, "system/.aemu-parked/" + rel.replace('/', '#')).isFile

    /** this tree is a Project A one: the Hyper-V connection library and the Hyper-V EGL are in it */
    fun isTree(root: File): Boolean =
        File(root, "system/lib/libOpenglSystemCommonHyperv.so").isFile && has(root, "system/lib/egl/libEGL_hyperv.so") &&
            has(root, "system/lib/hw/hwcomposer.hyperv.so")

    /** the name is one of the kept files (the last part of its path) */
    fun isKeptName(name: String) = KEPT.any { it.substringAfterLast('/') == name }
}
