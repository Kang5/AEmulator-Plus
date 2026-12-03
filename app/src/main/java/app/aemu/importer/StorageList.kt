package app.aemu.importer

import java.io.File
import java.util.zip.ZipFile

/**
 * Тома хранилища прошивки из res/xml/storage_list.xml внутри framework-res.apk (бинарный XML).
 * MountService 4.x знает тома только отсюда и падает, если vold не сообщил о каком-то из них
 * (Samsung: /storage/extSdCard, /storage/UsbDrive…).
 */
object StorageList {
    data class Volume(val mountPoint: String, val emulated: Boolean, val removable: Boolean, val primary: Boolean)

    fun read(root: File): List<Volume> {
        val apk = File(root, "system/framework/framework-res.apk")
        if (!apk.isFile) return emptyList()
        return runCatching {
            ZipFile(apk).use { z ->
                // res/xml/ first; a firmware may also (or only) carry it under a qualified folder (res/xml-sw600dp/ on a tablet),
                // and MountService reads whichever one the device configuration selects
                val entries = z.entries().asSequence()
                    .filter { Regex("res/xml[^/]*/storage_list\\.xml").matches(it.name) }
                    .sortedBy { if (it.name == "res/xml/storage_list.xml") "" else it.name }
                    .toList()
                entries.firstNotNullOfOrNull { e -> parse(z.getInputStream(e).readBytes()).takeIf { it.isNotEmpty() } } ?: emptyList()
            }
        }.getOrDefault(emptyList())
    }

    fun parse(d: ByteArray): List<Volume> = BinaryXml.elements(d, "storage").mapNotNull { element ->
        val attributes = element.attributes
        val mountPoint = attributes["mountPoint"]?.text?.takeIf { it.startsWith("/") } ?: return@mapNotNull null

        fun flag(name: String) = attributes[name]?.let { it.text?.equals("true", true) ?: (it.data != 0) } ?: false
        Volume(
            mountPoint = mountPoint,
            emulated = flag("emulated"),
            removable = flag("removable"),
            primary = flag("primary"),
        )
    }
}
