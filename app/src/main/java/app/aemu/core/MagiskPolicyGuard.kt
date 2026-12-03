package app.aemu.core

import java.io.File

/**
 * Keeps Magisk's su grants for user-installed apps across restarts of the VM.
 *
 * Why they were lost: Magisk's daemon drops a policy whose uid is no longer an installed app. It decides that by the owner
 * of each app's directory under /data/user_de/<user>/ (and /data/data). The guest's stat answers with the owner the guest
 * gave the directory (a chown, kept in an extended attribute) and root for everything else, so a user app whose directory
 * nobody chowned looks uninstalled and its policy is deleted. System apps are not affected: their uid is below 10000 and
 * Magisk never prunes those.
 *
 * Two layers, both host side (the native shim is not touched):
 *  1. [repairOwnersScript]: before the daemon's boot-complete stage, every installed app with an app uid gets its
 *     user_de / data directory chowned to that uid when it reads as something else.
 *  2. [snapshot] / [restoreMissing]: the policies in magisk.db are copied before the daemon starts; after the boot stage,
 *     rows that disappeared for an app that is still installed are written back. The snapshot is taken again at every
 *     boot, so a grant the user revoked (row deleted) in an earlier session is not brought back.
 */
object MagiskPolicyGuard {
    private const val SNAP = "data/adb/aemu-policies.snap"
    private const val DB = "data/adb/magisk.db"
    private const val APP_START = 10000

    data class Policy(val uid: Int, val policy: Int, val until: Long, val logging: Int, val notification: Int)

    /** The policies currently in magisk.db, read from a private copy so the daemon's own handle is never disturbed. */
    fun readDb(root: File, tmpDir: File): List<Policy>? {
        val db = File(root, DB)
        if (!db.isFile) return null
        val copy = File(tmpDir, "aemu-magisk-policies.db")
        return runCatching {
            for (s in listOf("", "-journal", "-wal", "-shm")) {
                val to = File(copy.path + s); to.delete()
                val from = File(db.path + s)
                if (from.isFile) from.copyTo(to, overwrite = true)
            }
            val out = ArrayList<Policy>()
            android.database.sqlite.SQLiteDatabase.openDatabase(copy.path, null, android.database.sqlite.SQLiteDatabase.OPEN_READONLY).use { d ->
                d.rawQuery("SELECT uid, policy, until, logging, notification FROM policies", null).use { c ->
                    while (c.moveToNext()) out += Policy(c.getInt(0), c.getInt(1), c.getLong(2), c.getInt(3), c.getInt(4))
                }
            }
            out
        }.also { for (s in listOf("", "-journal", "-wal", "-shm")) File(copy.path + s).delete() }
            .getOrNull()
    }

    /** Before the daemon starts: remember the grants of user apps (uid >= 10000). An unreadable or missing db leaves the old snapshot. */
    fun snapshot(root: File, tmpDir: File, log: (String) -> Unit) {
        val rows = readDb(root, tmpDir) ?: return
        val apps = rows.filter { it.uid % 100000 >= APP_START }
        val f = File(root, SNAP)
        runCatching {
            f.parentFile?.mkdirs()
            f.writeText(apps.joinToString("\n", postfix = if (apps.isEmpty()) "" else "\n") { "${it.uid} ${it.policy} ${it.until} ${it.logging} ${it.notification}" })
            if (apps.isNotEmpty()) log("magisk: su grants of ${apps.size} app(s) remembered")
        }.onFailure { log("magisk: could not save the su grants: ${it.message}") }
    }

    private fun loadSnapshot(root: File): List<Policy> = runCatching {
        File(root, SNAP).takeIf { it.isFile }?.readLines()?.mapNotNull { l ->
            val p = l.trim().split(' ')
            if (p.size < 5) null else Policy(p[0].toInt(), p[1].toInt(), p[2].toLong(), p[3].toInt(), p[4].toInt())
        }
    }.getOrNull() ?: emptyList()

    /** Uids of the apps packages.xml lists (appId space, per user the same app id). */
    private fun installedAppIds(root: File): Set<Int> = runCatching {
        val text = File(root, "data/system/packages.xml").readText()
        val shared = HashMap<String, Int>()
        for (m in Regex("<shared-user name=\"([^\"]+)\"[^>]*?\\suserId=\"(\\d+)\"").findAll(text)) shared[m.groupValues[1]] = m.groupValues[2].toInt()
        val ids = HashSet<Int>()
        for (m in Regex("<package name=\"[^\"]+\"[^>]*?>").findAll(text)) {
            val tag = m.value
            val id = Regex("\\suserId=\"(\\d+)\"").find(tag)?.groupValues?.get(1)?.toIntOrNull()
                ?: Regex("\\ssharedUserId=\"([^\"]+)\"").find(tag)?.groupValues?.get(1)?.let { shared[it] }
            if (id != null && id >= APP_START) ids += id
        }
        ids
    }.getOrDefault(emptySet())

    /**
     * After the daemon's boot stage: the SQL that puts back the snapshot's rows that are gone from magisk.db, for apps that are
     * still installed. Empty when nothing is missing.
     */
    fun missingStatements(root: File, tmpDir: File): List<String> {
        val snap = loadSnapshot(root)
        if (snap.isEmpty()) return emptyList()
        val have = (readDb(root, tmpDir) ?: return emptyList()).map { it.uid }.toSet()
        val installed = installedAppIds(root)
        return snap.filter { it.uid !in have && (it.uid % 100000) in installed }.map {
            "REPLACE INTO policies (uid,policy,until,logging,notification) VALUES(${it.uid},${it.policy},${it.until},${it.logging},${it.notification})"
        }
    }

    /**
     * A guest shell script (sh): gives the directories of every installed app the owner Magisk expects. Prints one line per
     * directory it had to change. Only directories that exist and read as another owner are touched.
     */
    val repairOwnersScript: String = """
        pm list packages -U 2>/dev/null | while read l; do
          l=${'$'}{l#package:}; pkg=${'$'}{l%% *}; uid=${'$'}{l##*uid:}
          case "${'$'}uid" in ''|*[!0-9]*) continue;; esac
          [ "${'$'}uid" -ge $APP_START ] || continue
          for d in /data/user_de/0/${'$'}pkg /data/data/${'$'}pkg; do
            [ -d "${'$'}d" ] || continue
            cur=${'$'}(stat -c %u "${'$'}d" 2>/dev/null)
            [ "${'$'}cur" = "${'$'}uid" ] && continue
            chown ${'$'}uid:${'$'}uid "${'$'}d" 2>/dev/null && echo "${'$'}d ${'$'}cur->${'$'}uid"
          done
        done
    """.trimIndent()
}
