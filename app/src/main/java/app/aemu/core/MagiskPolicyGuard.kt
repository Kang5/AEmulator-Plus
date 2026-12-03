/* AEmulator Plus addition, 2026-12-04. GPL-3.0; see LICENSE. */
package app.aemu.core

/**
 * Gives every installed app's directories the owner Magisk expects.
 *
 * The daemon decides that a uid still is an installed app by the owner of /data/user_de/<user>/<pkg> (and /data/data), and
 * in this VM such a directory reads as root unless the guest chowned it: the shim answers a stat with the owner the guest
 * gave the file (kept in an extended attribute) and root for everything else. A user app whose directory nobody chowned
 * therefore looks uninstalled — it drops out of the manager's list and its su requests are not attributed to it.
 * [repairOwnersScript] puts those owners right just before the daemon's boot stage.
 *
 * This is the preventive half only. The rows a boot still loses are handled by [RootGrants], which mirrors the allow list
 * while the VM runs and writes back whatever is missing: on this firmware the mirror is what actually keeps the grants,
 * whereas a snapshot-and-restore kept in this class was measured not to (Magisk's pruning did not follow the owner rule
 * the snapshot relied on, and packages.xml did not yield the uids it needed).
 */
object MagiskPolicyGuard {
    private const val APP_START = 10000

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
