/* Added for AEmulator Plus, 2026-11-15: the HTTP debugger. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.netdebug

import java.io.File

/**
 * Puts the debugger's CA into the firmware's trust store (the tree of the VM on the phone), and takes it out again.
 *  - 4.0+: system/etc/security/cacerts/<subject hash>.0, one file per certificate;
 *  - 14+: the same in the Conscrypt module's directory (apex/com.android.conscrypt/cacerts) when the tree has one;
 *  - 1.x-3.x: the BKS store system/etc/security/cacerts.bks (the original is kept next to it, once).
 * - 16+: Certificate Transparency. Android 17 requires SCTs for every certificate that chains to a system-store CA (apps targeting 37,
 *   which is the default for new apps), and a certificate minted on the fly has none: the guest answers the handshake with
 *   "certificate unknown" however well the CA is installed. Android's policy switches CT enforcement off when the device has no
 *   CT log list, so the firmware's lists (data/misc/keychain/ct/v1|v2|v3, and wherever the Conscrypt module or /system keeps a
 *   copy) are set aside while the debugger is on ([muteCt]) and put back when it is off.
 * Nothing is written when the VM does not use the debugger, and [uninstall] leaves the store as the firmware shipped it.
 */
object GuestTrust {
    const val ALIAS = "aemu-http-debugger"
    private const val BACKUP = ".aemu-orig"
    /** a CT log list that was set aside: "<name>.aemu-ct-off" in the same directory */
    private const val CT_ASIDE = ".aemu-ct-off"
    private val CT_LISTS = setOf("log_list.json", "log_list.ctfb")
    /** where a CT log list can live in the tree (data/misc/keychain/ct is the updatable copy, the others ship with the firmware) */
    private val CT_ROOTS = listOf("data/misc/keychain", "apex/com.android.conscrypt", "system/etc")

    fun install(root: File, ca: CertAuthority, log: (String) -> Unit = {}): List<String> {
        val done = ArrayList<String>()
        val pem = ca.caPem.toByteArray(Charsets.US_ASCII)
        val dirs = listOf("system/etc/security/cacerts", "apex/com.android.conscrypt/cacerts")
        for (rel in dirs) {
            val d = File(root, rel)
            // the system one is made for every image that has a /system/etc/security at all (4.0+ reads it; 1.x-3.x ignore it)
            if (d.isDirectory || (rel.startsWith("system") && File(root, "system/etc/security").isDirectory)) runCatching {
                mkdirsOpen(root, d)
                val f = File(d, ca.trustFileName)
                if (!f.isFile || !f.readBytes().contentEquals(pem)) f.writeBytes(pem)
                // The app's umask leaves a new file 0600. Guest apps run as their own (non-root) uids and have to be able to
                // read the CA, or they see an unknown issuer and answer the handshake with "certificate unknown". This is
                // done on every start, also when the content is already right: an earlier build left such files behind.
                f.setReadable(true, false)
                done += rel + "/" + f.name
            }.onFailure { log("netdebug: cannot write $rel: $it") }
        }
        val bks = File(root, "system/etc/security/cacerts.bks")
        if (bks.isFile) runCatching {
            val cur = bks.readBytes()
            val bak = File(bks.parentFile, bks.name + BACKUP)
            if (!bak.exists()) bak.writeBytes(cur)
            val have = Bks.read(cur)?.entries?.any { it.alias == ALIAS && it.cert.contentEquals(ca.caDer) } == true
            if (!have) {
                val n = Bks.addCertificate(cur, ALIAS, ca.caDer)
                if (n == null) log("netdebug: cacerts.bks is not a certificate store this tool can rewrite; left alone")
                else { bks.writeBytes(n); bks.setReadable(true, false); done += "system/etc/security/cacerts.bks" }
            } else { bks.setReadable(true, false); done += "system/etc/security/cacerts.bks" }
        }.onFailure { log("netdebug: cannot update cacerts.bks: $it") }
        muteCt(root, log)
        return done
    }

    /** every file named like a CT log list under [dir] (depth-limited; links are followed only while they stay inside [root]) */
    private fun findCt(root: File, dir: File, suffix: String, depth: Int, seen: HashSet<String>, out: MutableList<File>) {
        if (depth > 8) return
        val canon = runCatching { dir.canonicalPath }.getOrNull() ?: return
        if (!canon.startsWith(root.canonicalPath) || !seen.add(canon)) return
        for (f in dir.listFiles().orEmpty()) {
            if (f.isDirectory) findCt(root, f, suffix, depth + 1, seen, out)
            else if (f.isFile && (if (suffix.isEmpty()) f.name in CT_LISTS else f.name.endsWith(suffix) && f.name.removeSuffix(suffix) in CT_LISTS)) out += f
        }
    }

    /**
     * Sets the guest's CT log lists aside (renamed, kept) so that Android 16+ finds no list and does not enforce CT.
     */
    private fun muteCt(root: File, log: (String) -> Unit) {
        val found = ArrayList<File>()
        val seen = HashSet<String>()
        for (rel in CT_ROOTS) File(root, rel).takeIf { it.isDirectory }?.let { findCt(root, it, "", 0, seen, found) }
        var n = 0
        for (f in found) runCatching {
            val aside = File(f.parentFile, f.name + CT_ASIDE)
            if (aside.exists()) aside.delete()
            if (f.renameTo(aside)) n++ else log("netdebug: cannot set aside the CT log list ${f.relativeTo(root).path}")
        }.onFailure { log("netdebug: CT log list ${f.name}: $it") }
        if (found.isEmpty()) log("netdebug: no CT log list in the guest tree (Android 16+ does not enforce Certificate Transparency without one)")
        if (n > 0) log("netdebug: $n CT log list(s) set aside (Android 17 would refuse certificates without SCTs): " + found.joinToString { it.relativeTo(root).path })
    }

    /** puts the CT log lists set aside by [muteCt] back (a list that has been written again in the meantime is kept, the old one dropped) */
    private fun unmuteCt(root: File) {
        val found = ArrayList<File>()
        val seen = HashSet<String>()
        for (rel in CT_ROOTS) File(root, rel).takeIf { it.isDirectory }?.let { findCt(root, it, CT_ASIDE, 0, seen, found) }
        for (aside in found) runCatching {
            val orig = File(aside.parentFile, aside.name.removeSuffix(CT_ASIDE))
            if (orig.exists()) aside.delete() else aside.renameTo(orig)
        }
    }

    /** [d] and every directory [mkdirs] has to create above it (up to [root]) readable and searchable by the guest's other uids */
    private fun mkdirsOpen(root: File, d: File) {
        val made = ArrayList<File>()
        var p: File? = d
        while (p != null && !p.exists() && p != root) { made += p; p = p.parentFile }
        d.mkdirs()
        for (m in made) { m.setReadable(true, false); m.setExecutable(true, false) }
        d.setReadable(true, false); d.setExecutable(true, false)
    }

    fun uninstall(root: File, ca: CertAuthority) {
        runCatching { unmuteCt(root) }
        for (rel in listOf("system/etc/security/cacerts", "apex/com.android.conscrypt/cacerts")) {
            runCatching { File(File(root, rel), ca.trustFileName).takeIf { it.isFile }?.delete() }
        }
        val bks = File(root, "system/etc/security/cacerts.bks")
        val bak = File(bks.parentFile, bks.name + BACKUP)
        runCatching {
            if (bak.isFile) { bak.copyTo(bks, overwrite = true); bak.delete() }
        }
    }
}
