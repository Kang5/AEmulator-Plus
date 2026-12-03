package app.aemu.core

import android.content.ContentValues
import android.database.Cursor
import android.database.sqlite.SQLiteDatabase
import app.aemu.importer.BinaryXml
import org.w3c.dom.Document
import org.w3c.dom.Element
import org.xml.sax.InputSource
import java.io.File
import java.io.StringReader
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.util.zip.ZipFile
import javax.xml.parsers.DocumentBuilderFactory
import javax.xml.transform.TransformerFactory
import javax.xml.transform.dom.DOMSource
import javax.xml.transform.stream.StreamResult

internal object SimApns {
    private const val SYSTEM_CONFIG = "system/etc/apns-conf.xml"
    private const val APN = "aemu-internet"
    private const val NAME = "AEmulator Internet"
    private const val PROVIDER = "com.android.providers.telephony"
    private val deletedStatuses = setOf(2, 3, 5, 6)
    private val databases = listOf(
        "data/user_de/0/$PROVIDER/databases/telephony.db",
        "data/data/$PROVIDER/databases/telephony.db",
        "dbdata/databases/$PROVIDER/telephony.db",
    )

    fun automaticOperator(root: File): Pair<String, String> =
        runCatching { externalOperators(guestFile(root, SYSTEM_CONFIG)).firstOrNull() }.getOrNull() ?: ("310" to "260")

    fun firmwareOperators(root: File, api: Int): Set<Pair<String, String>> {
        val config = runCatching { externalOperators(configFile(root, api)) }.getOrDefault(emptySet())
        val embedded = embeddedApns(root).filter { it.name == "apn" }.mapNotNull { element ->
            operator(value = { element.attributes[it]?.text })
        }
        return config + embedded
    }

    fun ensureDefault(root: File, api: Int, mcc: String, mnc: String, log: (String) -> Unit) {
        val numeric = mcc + mnc

        if (!validOperator(mcc, mnc)) return
        runCatching {
            if (ensureConfig(root, api, mcc, mnc)) log("radio: added a fallback APN for $numeric to the guest APN configuration")
        }.onFailure { log("radio: could not update APN configuration for $numeric: ${it.message}") }
        databases.mapNotNull { runCatching { guestFile(root, it) }.getOrNull()?.takeIf(File::isFile) }
            .distinct().forEach { file ->
                runCatching {
                    if (ensureDatabase(file, mcc, mnc)) log("radio: added a fallback APN for $numeric to ${file.relativeTo(root.canonicalFile)}")
                }.onFailure { log("radio: could not update the guest APN database for $numeric: ${it.message}") }
            }
    }

    private fun ensureConfig(root: File, api: Int, mcc: String, mnc: String): Boolean {
        val config = configFile(root, api)
        val embedded = embeddedApns(root)
        val selected = mcc to mnc
        val version = embedded.firstOrNull { it.name == "apns" }?.attributes?.get("version")
        val document = if (config.isFile && config.length() > 0) readConfig(config) else newDocument()

        if (embedded.any { element ->
                element.name == "apn" && operator(value = { element.attributes[it]?.text }) == selected
            }) return false
        if (entries(document).any { operator(it::getAttribute, includeFallback = true) == selected }) return false

        if (document.documentElement == null) {
            val apnVersion = version?.let { it.text?.toIntOrNull() ?: it.data }?.takeIf { it > 0 }
                ?: error("the ROM's APN format version could not be read")
            document.appendChild(document.createElement("apns").apply { setAttribute("version", apnVersion.toString()) })
        }
        document.documentElement.appendChild(document.createTextNode("\n    "))
        document.documentElement.appendChild(document.createElement("apn").apply {
            setAttribute("carrier", NAME)
            setAttribute("mcc", mcc)
            setAttribute("mnc", mnc)
            setAttribute("apn", APN)
            setAttribute("type", "default")
        })
        document.documentElement.appendChild(document.createTextNode("\n"))
        writeConfig(config, document)
        return true
    }

    private fun ensureDatabase(file: File, mcc: String, mnc: String): Boolean {
        val numeric = mcc + mnc
        val values = ContentValues().apply {
            put("name", NAME)
            put("numeric", numeric)
            put("mcc", mcc)
            put("mnc", mnc)
            put("apn", APN)
            put("type", "default")
        }

        SQLiteDatabase.openDatabase(file.path, null, SQLiteDatabase.OPEN_READWRITE) { }.use { db ->
            db.beginTransaction()
            try {
                db.query("carriers", null, "numeric=?", arrayOf(numeric), null, null, null).use { rows ->
                    val columns = rows.columnNames.toSet()

                    if (hasDefault(rows)) return false
                    if ("carrier_enabled" in columns) values.put("carrier_enabled", 1)
                    if ("protocol" in columns) values.put("protocol", "IP")
                    if ("roaming_protocol" in columns) values.put("roaming_protocol", "IP")
                    if ("authtype" in columns) values.put("authtype", -1)
                }
                db.insertOrThrow("carriers", null, values)
                db.setTransactionSuccessful()
                return true
            } finally {
                db.endTransaction()
            }
        }
    }

    private fun hasDefault(rows: Cursor): Boolean {
        val apn = rows.getColumnIndexOrThrow("apn")
        val type = rows.getColumnIndexOrThrow("type")
        val enabled = rows.getColumnIndex("carrier_enabled")
        val mvno = rows.getColumnIndex("mvno_type")
        val edited = rows.getColumnIndex("edited")

        while (rows.moveToNext()) {
            val apnName = rows.getString(apn)

            if (apnName == APN) return true
            if (apnName.isNullOrBlank() || (enabled >= 0 && rows.getInt(enabled) == 0)) continue
            if (mvno >= 0 && !rows.getString(mvno).isNullOrBlank()) continue
            if (edited >= 0 && rows.getInt(edited) in deletedStatuses) continue
            if (defaultType(rows.getString(type))) return true
        }
        return false
    }

    private fun externalOperators(file: File): Set<Pair<String, String>> =
        if (file.isFile && file.length() > 0) entries(readConfig(file)).mapNotNull { operator(it::getAttribute) }.toSet() else emptySet()

    private fun entries(document: Document): List<Element> {
        val children = document.documentElement?.childNodes ?: return emptyList()
        return (0 until children.length).mapNotNull { children.item(it) as? Element }.filter { it.tagName == "apn" }
    }

    private fun readConfig(file: File): Document {
        val content = file.readText().removePrefix("\uFEFF")
        val builder = DocumentBuilderFactory.newInstance().newDocumentBuilder()

        require("<!DOCTYPE" !in content) { "APN configuration contains a document type declaration" }
        return builder.parse(InputSource(StringReader(content))).also {
            require(it.documentElement.tagName == "apns") { "invalid APN configuration root" }
        }
    }

    private fun newDocument(): Document = DocumentBuilderFactory.newInstance().newDocumentBuilder().newDocument()

    private fun writeConfig(file: File, document: Document) {
        val parent = file.parentFile ?: error("missing APN configuration directory")
        val timestamp = file.lastModified()

        val temporary = File.createTempFile("apns-", ".xml", parent.apply { mkdirs() })

        try {
            temporary.outputStream().use { output ->
                TransformerFactory.newInstance().newTransformer().transform(DOMSource(document), StreamResult(output))
            }
            temporary.setReadable(true, false)
            if (timestamp > 0) temporary.setLastModified(timestamp)
            Files.move(temporary.toPath(), file.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
        } finally {
            temporary.delete()
        }
    }

    private fun configFile(root: File, api: Int): File {
        val system = guestFile(root, SYSTEM_CONFIG)
        val alternatives = when {
            api >= 29 -> listOf("oem/telephony/apns-conf.xml", "product/etc/apns-conf.xml", "data/misc/apns/apns-conf.xml")
            api >= 26 -> listOf("oem/telephony/apns-conf.xml", "data/misc/apns/apns-conf.xml")
            api >= 21 -> listOf("oem/telephony/apns-conf.xml", "data/misc/apns-conf.xml")
            else -> emptyList()
        }
        val present = alternatives.map { guestFile(root, it) }.filter(File::isFile)

        return if (api >= 29) present.lastOrNull() ?: system
        else (listOf(system) + present).maxByOrNull(File::lastModified) ?: system
    }

    private fun embeddedApns(root: File): List<BinaryXml.Element> = runCatching {
        ZipFile(guestFile(root, "system/framework/framework-res.apk")).use { zip ->
            val entry = zip.getEntry("res/xml/apns.xml") ?: return@use emptyList()
            zip.getInputStream(entry).use { BinaryXml.elements(it.readBytes(), "apns", "apn") }
        }
    }.getOrDefault(emptyList())

    private fun guestFile(root: File, path: String): File {
        val file = File(root, path).canonicalFile

        require(file.toPath().startsWith(root.canonicalFile.toPath())) { "APN path is outside the VM: $path" }
        return file
    }

    private fun operator(value: (String) -> String?, includeFallback: Boolean = false): Pair<String, String>? {
        val mcc = value("mcc").orEmpty()
        val mnc = value("mnc").orEmpty()
        val apn = value("apn")

        if (!validOperator(mcc, mnc) || apn.isNullOrBlank() || (!includeFallback && apn == APN)) return null
        if (value("carrier_enabled") == "false" || value("carrier_enabled") == "0" || !value("mvno_type").isNullOrBlank()) return null
        return (mcc to mnc).takeIf { defaultType(value("type")) }
    }

    private fun validOperator(mcc: String, mnc: String): Boolean =
        SimCard.codeValid(mcc, mnc) && mcc.all { it in '0'..'9' } && mnc.all { it in '0'..'9' }

    private fun defaultType(type: String?): Boolean =
        type.isNullOrBlank() || type.split(',').any { token -> token.trim().let { it == "default" || it == "*" } }
}
