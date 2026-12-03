/* AEmulator Plus addition, 2026-12-02. GPL-3.0; see LICENSE. */
package app.aemu.core

import android.database.sqlite.SQLiteDatabase
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/**
 * A host-side copy of the allow list in `/data/adb/magisk.db`.
 *
 * The Magisk app grants a su request by writing a row into the daemon's `policies` table, and the daemon reads that table
 * at every request. In this VM the table does not always survive a reboot: `/data/adb/magisk.db` is a guest file that the
 * daemon keeps at mode 000, and the guest's "root" is a plain host user (see [MagiskCore.fixDbMode]) — a boot in which the
 * file cannot be opened leaves the daemon without a database, and the grants the user made look like they were never given
 * (the app has to be ticked again in the Magisk app).
 *
 * So the app keeps the last allow rows it saw in `<root>/data/adb/aemu-root-grants` (a plain text file, readable in the
 * export) and puts any row that is missing back at the next boot. Only rows that were *observed* as allowed are kept, the
 * mirror follows the table while the VM runs (a revoked or deleted entry drops out within [POLL_MS]), and a row that is
 * still in the table is never touched — this is a repair of a lost entry, not a second policy store.
 *
 * Each row also carries the package that owned the uid when it was seen: an uid is only unique inside one installation, so
 * a row is not restored when that uid now belongs to a different app (or to none).
 */
object RootGrants {

    private const val MIRROR = "data/adb/aemu-root-grants"

    /** How often the table is copied while the VM runs: a revocation is in the mirror at most this long after it was made. */
    const val POLL_MS = 5_000L

    data class Row(val uid: Int, val policy: Int, val until: Long, val pkg: String = "")

    /** The `policies` table as the daemon has it, or null when the file cannot be read (it is 000, busy, or not a database). */
    fun read(root: File): List<Row>? {
        val db = MagiskCore.resolveInRoot(root, "/data/adb/magisk.db") ?: return null
        if (!db.isFile) return null
        return runCatching {
            SQLiteDatabase.openDatabase(db.path, null, SQLiteDatabase.OPEN_READONLY).use { d ->
                d.rawQuery("SELECT uid,policy,until FROM policies", null).use { c ->
                    val out = ArrayList<Row>()
                    while (c.moveToNext()) out += Row(c.getInt(0), c.getInt(1), c.getLong(2))
                    out
                }
            }
        }.getOrNull()
    }

    /** The rows a reboot has to bring back: allowed, not expired, and gone from the table. */
    fun missing(live: List<Row>, mirror: List<Row>, now: Long = System.currentTimeMillis() / 1000): List<Row> =
        mirror.filter { m ->
            m.policy == 2 && (m.until == 0L || m.until > now) && live.none { it.uid == m.uid }
        }

    fun load(root: File): List<Row> = runCatching {
        val f = File(root, MIRROR)
        if (!f.isFile) return emptyList()
        f.readLines().mapNotNull { line ->
            val p = line.trim().split(' ')
            if (p.size < 3) return@mapNotNull null
            val uid = p[0].toIntOrNull() ?: return@mapNotNull null
            val policy = p[1].toIntOrNull() ?: return@mapNotNull null
            val until = p[2].toLongOrNull() ?: 0L
            Row(uid, policy, until, if (p.size > 3) p[3] else "")
        }
    }.getOrDefault(emptyList())

    /** Writes the allow rows (only) as the mirror. */
    fun write(root: File, rows: List<Row>) {
        runCatching {
            val out = rows.filter { it.policy == 2 }.distinctBy { it.uid }
                .joinToString("\n") { "${it.uid} ${it.policy} ${it.until}${if (it.pkg.isEmpty()) "" else " " + it.pkg}" }
            val f = File(root, MIRROR)
            f.parentFile?.mkdirs()
            val tmp = File(f.path + ".part")
            tmp.writeText(if (out.isEmpty()) "" else out + "\n")
            tmp.setReadable(true, true)
            Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING)
        }
    }
}
