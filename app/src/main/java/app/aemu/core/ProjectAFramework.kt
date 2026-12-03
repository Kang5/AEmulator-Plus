/* Added for AEmulator Plus, 2026-11-30. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32

/**
 * Windows 10 Mobile "Project A" (Android 4.4.4): framework-res has config_enableWallpaperService = false (Windows draws the
 * wallpaper), so system_server never registers "wallpaper" and WallpaperManager.getCurrentWallpaperLocked() dereferences a null
 * IWallpaperManager. Home.apk (the only launcher) calls peekWallpaper() in onCreate and dies with a NullPointerException.
 * The bool is flipped in place in resources.arsc (stored, not compressed, in this firmware); the zip CRC is rewritten.
 */
object ProjectAFramework {
    private const val KEY = "config_enableWallpaperService"

    fun enableWallpaperService(root: File, log: (String) -> Unit) {
        val apk = File(root, "system/framework/framework-res.apk")
        if (!apk.isFile || !HyperVGraphics.isTree(root)) return
        runCatching {
            RandomAccessFile(apk, "rw").use { f ->
                val e = findStored(f, "resources.arsc") ?: run { log("framework-res: resources.arsc is not a stored entry, wallpaper service left as it is"); return }
                val arsc = ByteArray(e.size.toInt()); f.seek(e.dataOff); f.readFully(arsc)
                val at = findBool(arsc) ?: run { log("framework-res: $KEY not found"); return }
                val bb = ByteBuffer.wrap(arsc).order(ByteOrder.LITTLE_ENDIAN)
                if (bb.getInt(at) == -1) return
                bb.putInt(at, -1)
                f.seek(e.dataOff + at); f.write(arsc, at, 4)
                val crc = CRC32().apply { update(arsc) }.value.toInt()
                for (off in longArrayOf(e.localOff + 14, e.centralOff + 16)) { f.seek(off); f.write(le32(crc)) }
                log("framework-res: $KEY set to true (Windows 10 Mobile has no wallpaper service of its own; Home.apk needs one)")
            }
        }.onFailure { log("framework-res wallpaper patch: ${it.message}") }
    }

    private fun le32(v: Int) = byteArrayOf(v.toByte(), (v shr 8).toByte(), (v shr 16).toByte(), (v shr 24).toByte())

    private class Ent(val size: Long, val dataOff: Long, val localOff: Long, val centralOff: Long)

    private fun findStored(f: RandomAccessFile, name: String): Ent? {
        val len = f.length()
        val tail = ByteArray(minOf(len, 70000L).toInt()); f.seek(len - tail.size); f.readFully(tail)
        val t = ByteBuffer.wrap(tail).order(ByteOrder.LITTLE_ENDIAN)
        var eocd = -1
        for (i in tail.size - 22 downTo 0) if (t.getInt(i) == 0x06054b50) { eocd = i; break }
        if (eocd < 0) return null
        val count = t.getShort(eocd + 10).toInt() and 0xffff
        var cd = t.getInt(eocd + 16).toLong() and 0xffffffffL
        repeat(count) {
            val h = ByteArray(46); f.seek(cd); f.readFully(h)
            val b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN)
            val method = b.getShort(10).toInt(); val csize = b.getInt(20).toLong() and 0xffffffffL
            val nl = b.getShort(28).toInt() and 0xffff; val xl = b.getShort(30).toInt() and 0xffff; val cl = b.getShort(32).toInt() and 0xffff
            val lo = b.getInt(42).toLong() and 0xffffffffL
            val nm = ByteArray(nl); f.readFully(nm)
            if (String(nm) == name) {
                if (method != 0) return null
                val lh = ByteArray(30); f.seek(lo); f.readFully(lh)
                val l = ByteBuffer.wrap(lh).order(ByteOrder.LITTLE_ENDIAN)
                val data = lo + 30 + (l.getShort(26).toInt() and 0xffff) + (l.getShort(28).toInt() and 0xffff)
                return Ent(csize, data, lo, cd)
            }
            cd += 46 + nl + xl + cl
        }
        return null
    }

    /** offset of the Res_value data word of the bool entry, or null */
    private fun findBool(d: ByteArray): Int? {
        val b = ByteBuffer.wrap(d).order(ByteOrder.LITTLE_ENDIAN)
        fun u16(o: Int) = b.getShort(o).toInt() and 0xffff
        fun pool(off: Int): List<String> {
            val n = b.getInt(off + 8); val utf8 = b.getInt(off + 16) and 0x100 != 0; val ss = b.getInt(off + 20)
            return List(n) { i ->
                var so = off + ss + b.getInt(off + 28 + 4 * i)
                if (utf8) {
                    so += if (d[so].toInt() and 0x80 != 0) 2 else 1
                    so += if (d[so].toInt() and 0x80 != 0) 2 else 1
                    var e = so; while (d[e] != 0.toByte()) e++
                    String(d, so, e - so, Charsets.UTF_8)
                } else String(d, so + 2, 2 * u16(so), Charsets.UTF_16LE)
            }
        }
        var o = u16(2); o += b.getInt(o + 4)
        if (u16(o) != 0x200) return null
        val pk = o
        val types = pool(pk + b.getInt(pk + 268)); val keys = pool(pk + b.getInt(pk + 276))
        val bi = types.indexOf("bool") + 1; val ki = keys.indexOf(KEY)
        if (bi <= 0 || ki < 0) return null
        var p = pk + b.getInt(pk + 268); p += b.getInt(p + 4); p += b.getInt(p + 4)
        val end = pk + b.getInt(pk + 4)
        while (p < end) {
            val t = u16(p); val hs = u16(p + 2); val sz = b.getInt(p + 4)
            if (t == 0x201 && (d[p + 8].toInt() and 0xff) == bi) {
                val cnt = b.getInt(p + 12); val es = b.getInt(p + 16)
                for (i in 0 until cnt) {
                    val eo = b.getInt(p + hs + 4 * i); if (eo == -1) continue
                    val e = p + es + eo
                    if (b.getInt(e + 4) == ki) return e + 12
                }
            }
            p += sz
        }
        return null
    }
}
