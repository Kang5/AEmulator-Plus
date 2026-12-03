package app.aemu.core

/** Parses `dumpsys SurfaceFlinger` to find out which layer is on top of the screen, and whether it is really drawn. */
internal object BootAnimLayer {
    private val layerLine = Regex("""^\+ \S+(?: 0x[0-9a-fA-F]+)? \((.+)\)\s*$""")
    private val flagsRe = Regex("""\bflags=0x([0-9a-fA-F]+)""")
    private val alphaHexRe = Regex("""\balpha=0x([0-9a-fA-F]+)""")
    private val alphaDecRe = Regex("""\balpha=([0-9]*\.[0-9]+)""")
    private val bufferRe = Regex("""activeBuffer=\[\s*(\d+)x\s*(\d+)""")
    private val sizeRe = Regex("""\bsize=\(\s*(\d+),\s*(\d+)\)""")
    private val visRegionRe = Regex("""[Rr]egion\s+visibleRegion[^\n]*\n((?:[ \t]*\[[^\n]*\][ \t]*\n?)*)""")
    private val rectRe = Regex("""\[\s*(-?\d+),\s*(-?\d+),\s*(-?\d+),\s*(-?\d+)\s*\]""")

    /** One entry of the layer list: its name and the indented detail lines that follow it. */
    class Layer(val name: String, val detail: String)

    /**
     * SurfaceFlinger's "Visible layers" section lists every layer of the current state in z order, bottom to top, whether
     * or not it is hidden, transparent, buffer-less or covered. Being last in this list does NOT mean being seen.
     */
    fun layers(dump: String): List<Layer> {
        val out = ArrayList<Layer>()
        var inSection = false
        var name: String? = null
        val sb = StringBuilder()
        fun flush() { name?.let { out += Layer(it, sb.toString()) }; name = null; sb.setLength(0) }
        for (line in dump.lineSequence()) {
            if (!inSection) { if (line.startsWith("Visible layers")) inSection = true; continue }
            val m = layerLine.matchEntire(line)
            if (m != null) { flush(); name = m.groupValues[1]; continue }
            // detail lines are indented; the first unindented non-layer line ends the section
            if (line.isNotEmpty() && line[0] != ' ' && line[0] != '\t' && line[0] != '+') break
            if (name != null) sb.append(line).append('\n')
        }
        flush()
        return out
    }

    /** Names of the layers, bottom to top. */
    fun visibleLayers(dump: String): List<String> = layers(dump).map { it.name }

    fun isBootAnim(name: String) = name.contains("BootAnimation", ignoreCase = true) || name.equals("bootanim", ignoreCase = true)

    /** True when the topmost layer of the list belongs to the boot animation (it may still be invisible: see [coverage]). */
    fun topIsBootAnim(dump: String): Boolean = visibleLayers(dump).lastOrNull()?.let(::isBootAnim) == true

    /** Result of [coverage]: [covers] is null when the dump has none of the fields needed to tell. */
    class Coverage(val covers: Boolean?, val reason: String)

    /**
     * Whether the layer really puts pixels on the screen. SurfaceFlinger itself draws a layer only when it is not hidden
     * (flags bit 0), its alpha is not 0, it has an active buffer, and its visible region is not empty. A dead client's
     * layer that fails one of these is still in the list, on top, and harmless.
     */
    fun coverage(l: Layer): Coverage {
        val d = l.detail
        var known = false
        flagsRe.find(d)?.let {
            known = true
            val f = it.groupValues[1].toLongOrNull(16) ?: 0L
            if (f and 1L != 0L) return Coverage(false, "the layer is flagged hidden (flags=0x${it.groupValues[1]})")
        }
        alphaHexRe.find(d)?.let {
            known = true
            if ((it.groupValues[1].toLongOrNull(16) ?: 1L) == 0L) return Coverage(false, "alpha is 0")
        } ?: alphaDecRe.find(d)?.let {
            known = true
            if ((it.groupValues[1].toDoubleOrNull() ?: 1.0) == 0.0) return Coverage(false, "alpha is 0")
        }
        bufferRe.find(d)?.let {
            known = true
            if (it.groupValues[1] == "0" || it.groupValues[2] == "0") return Coverage(false, "no active buffer")
        }
        sizeRe.find(d)?.let {
            known = true
            if (it.groupValues[1] == "0" || it.groupValues[2] == "0") return Coverage(false, "the layer has no size")
        }
        visRegionRe.find(d)?.let { m ->
            known = true
            var area = 0L
            for (r in rectRe.findAll(m.groupValues[1])) {
                val (l0, t, r0, b) = r.destructured
                area += maxOf(0L, r0.toLong() - l0.toLong()) * maxOf(0L, b.toLong() - t.toLong())
            }
            if (area == 0L) return Coverage(false, "its visible region is empty")
        }
        return if (known) Coverage(true, "hidden/alpha/buffer/visible region all say it is drawn")
        else Coverage(null, "the dump has no hidden/alpha/buffer/region fields")
    }
}
