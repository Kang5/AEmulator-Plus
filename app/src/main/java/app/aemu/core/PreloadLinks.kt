package app.aemu.core

import java.io.File
import java.nio.file.Files

/**
 * Samsung firmware of the Galaxy S II era keeps many of its stock apps (SecSettingsProvider, SecContactsProvider,
 * SecTelephonyProvider, SecSettings ...) on the /preload partition and leaves only links to them in /system/app, e.g.
 * `SecSettingsProvider.apk -> ../../preload/symlink/system/app/SecSettingsProvider.apk`. The Odin package carries that
 * partition as `hidden.img` (see PartitionNames.extraMount). Without it every such link dangles, PackageManager never
 * scans those apps and system_server dies at boot on "Failed to find provider info for settings": the boot animation
 * stays up for ever.
 */
object PreloadLinks {
    /** [total] system links that point into /preload, [dangling] of them lead nowhere, [sample] the first few names. */
    class Report(val total: Int, val dangling: Int, val sample: List<String>) {
        val broken get() = dangling > 0
    }

    private val DIRS = listOf("system/app", "system/priv-app", "system/framework")

    /** Never follows a link itself: only whether the target exists is asked, which cannot loop. Cheap: three directories, one level. */
    fun scan(root: File): Report {
        var total = 0
        var dangling = 0
        val sample = ArrayList<String>()
        for (d in DIRS) {
            val files = File(root, d).listFiles() ?: continue
            for (f in files) {
                val target = runCatching {
                    val p = f.toPath()
                    if (Files.isSymbolicLink(p)) Files.readSymbolicLink(p).toString() else null
                }.getOrNull() ?: continue
                if (!pointsIntoPreload(target)) continue
                total++
                if (!f.exists()) { // exists() follows the link: false for a dangling one
                    dangling++
                    if (sample.size < 5) sample.add(f.name)
                }
            }
        }
        return Report(total, dangling, sample)
    }

    /** `../../preload/symlink/...`, `/preload/symlink/...` or `preload/...`, whatever the number of `..`. */
    internal fun pointsIntoPreload(target: String): Boolean {
        val parts = target.split('/').filter { it.isNotEmpty() && it != "." && it != ".." }
        return parts.firstOrNull() == "preload"
    }

    /** One line for the import log and the diagnostic export; null when nothing is wrong. */
    fun describe(r: Report): String? =
        if (!r.broken) null
        else "${r.dangling} of ${r.total} system apps are links into /preload (e.g. ${r.sample.joinToString()}) and the /preload partition is empty: " +
            "the package had no hidden.img / preload.img, or it could not be read. Those apps include the settings provider, so this firmware will not finish booting. " +
            "Import the Odin package that holds hidden.img (for Samsung, the CODE_*.tar.md5)."
}
