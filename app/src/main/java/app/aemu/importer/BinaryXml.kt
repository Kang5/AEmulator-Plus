package app.aemu.importer

import java.nio.ByteBuffer
import java.nio.ByteOrder

internal object BinaryXml {
    data class Attribute(val text: String?, val data: Int)
    data class Element(val name: String, val attributes: Map<String, Attribute>)

    fun elements(bytes: ByteArray, vararg names: String): List<Element> {
        val buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val elements = ArrayList<Element>()
        var strings: List<String> = emptyList()
        var offset = 8

        while (offset + 8 <= bytes.size) {
            val type = buffer.getShort(offset).toInt() and 0xffff
            val headerSize = buffer.getShort(offset + 2).toInt() and 0xffff
            val size = buffer.getInt(offset + 4)
            if (headerSize < 8 || size < headerSize || size > bytes.size - offset) break
            when (type) {
                0x0001 -> strings = stringPool(buffer, offset)
                0x0102 -> readElement(buffer, offset, strings, names)?.let(elements::add)
            }
            offset += size
        }
        return elements
    }

    private fun readElement(buffer: ByteBuffer, offset: Int, strings: List<String>, names: Array<out String>): Element? {
        val extension = offset + 16
        val name = strings.getOrNull(buffer.getInt(extension + 4)) ?: return null
        val attributeStart = buffer.getShort(extension + 8).toInt() and 0xffff
        val attributeSize = buffer.getShort(extension + 10).toInt() and 0xffff
        val attributeCount = buffer.getShort(extension + 12).toInt() and 0xffff
        val attributes = HashMap<String, Attribute>()

        if (name !in names) return null
        repeat(attributeCount) { index ->
            val position = extension + attributeStart + index * attributeSize
            val key = strings.getOrNull(buffer.getInt(position + 4)) ?: return@repeat
            val raw = buffer.getInt(position + 8)
            val data = buffer.getInt(position + 16)
            val type = buffer.get(position + 15).toInt() and 0xff
            val text = strings.getOrNull(if (raw >= 0) raw else if (type == 3) data else -1)

            attributes[key] = Attribute(text, data)
        }
        return Element(name, attributes)
    }

    private fun stringPool(buffer: ByteBuffer, offset: Int): List<String> {
        val count = buffer.getInt(offset + 8)
        val utf8 = buffer.getInt(offset + 16) and 0x100 != 0
        val stringsStart = offset + buffer.getInt(offset + 20)

        require(count in 0..((buffer.limit() - offset - 28) / 4))
        return List(count) { index ->
            val position = stringsStart + buffer.getInt(offset + 28 + index * 4)

            if (utf8) utf8String(buffer, position) else utf16String(buffer, position)
        }
    }

    private fun utf8String(buffer: ByteBuffer, start: Int): String {
        val lengthOffset = start + if (buffer.get(start) >= 0) 1 else 2
        val firstLengthByte = buffer.get(lengthOffset).toInt() and 0xff
        val extended = firstLengthByte and 0x80 != 0
        val length = if (extended) ((firstLengthByte and 0x7f) shl 8) or
            (buffer.get(lengthOffset + 1).toInt() and 0xff) else firstLengthByte
        val position = lengthOffset + if (extended) 2 else 1

        require(length <= buffer.limit() - position)
        return String(ByteArray(length) { buffer.get(position + it) }, Charsets.UTF_8)
    }

    private fun utf16String(buffer: ByteBuffer, start: Int): String {
        val firstLengthWord = buffer.getShort(start).toInt() and 0xffff
        val extended = firstLengthWord and 0x8000 != 0
        val length = if (extended) ((firstLengthWord and 0x7fff) shl 16) or
            (buffer.getShort(start + 2).toInt() and 0xffff) else firstLengthWord
        val position = start + if (extended) 4 else 2

        require(length <= (buffer.limit() - position) / 2)
        return String(CharArray(length) { buffer.getChar(position + it * 2) })
    }
}
