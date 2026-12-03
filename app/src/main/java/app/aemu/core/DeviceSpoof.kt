/* Added for AEmulator Plus, 2026-12-03. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import kotlin.math.hypot
import kotlin.math.roundToInt

/**
 * Spoofed hardware facts: what the guest is told, nothing is emulated. Every value is optional; the "auto" value of each
 * field leaves the guest with what it saw before (the firmware's own or the app's default).
 */

/** Battery chemistry the guest reports in power_supply/battery/technology. [label] is the text the kernel writes. */
enum class BatteryTech(val id: String, val label: String) {
    LI_ION("li-ion", "Li-ion"),
    LI_POLY("li-poly", "Li-poly"),
    LIFEPO4("lifepo4", "LiFe"),
    NIMH("nimh", "NiMH"),
    NICD("nicd", "NiCd");

    companion object {
        fun parse(id: String): BatteryTech? = entries.firstOrNull { it.id == id }
    }
}

/**
 * The battery the guest reports (VM settings > Hardware > Battery). The charge level and charging state still follow the host
 * or the manual switch; only the cell's identity and condition are spoofed here.
 *
 * [tempC10] is tenths of a degree Celsius (the unit of /sys/class/power_supply/battery/temp), [mv] the voltage in millivolts,
 * [mah] the design capacity, [cycles] the charge cycle count. [AUTO_TEMP], 0 and -1 mean "not set".
 */
data class BatterySpoof(
    val tech: BatteryTech? = null,
    val tempC10: Int = AUTO_TEMP,
    val mv: Int = 0,
    val mah: Int = 0,
    val cycles: Int = -1,
) {
    val active: Boolean get() = tech != null || tempC10 != AUTO_TEMP || mv > 0 || mah > 0 || cycles >= 0

    /**
     * The power_supply files this spoof owns, relative to sys/class/power_supply, for a charge level of [percent].
     * The capacity is a design capacity: charge_full_design and charge_full carry it, charge_counter is the part of it left at
     * [percent], and the energy files use the nominal 3.85 V of a Li-ion cell.
     */
    fun sysfs(percent: Int): Map<String, String> {
        val m = linkedMapOf<String, String>()
        tech?.let { m["battery/technology"] = it.label }
        if (tempC10 != AUTO_TEMP) { m["battery/temp"] = tempC10.toString(); m["battery/batt_temp"] = tempC10.toString() }
        if (mv > 0) {
            m["battery/voltage_now"] = (mv * 1000L).toString()
            m["battery/voltage_avg"] = (mv * 1000L).toString()
            m["battery/batt_vol"] = mv.toString()
        }
        if (mah > 0) {
            val full = mah * 1000L                       // uAh
            val level = percent.coerceIn(0, 100)
            val energyFull = mah * 3850L                 // uWh at 3.85 V
            m["battery/charge_full_design"] = full.toString()
            m["battery/charge_full"] = full.toString()
            m["battery/charge_counter"] = (full * level / 100).toString()
            m["battery/energy_full_design"] = energyFull.toString()
            m["battery/energy_full"] = energyFull.toString()
            m["battery/energy_now"] = (energyFull * level / 100).toString()
        }
        if (cycles >= 0) m["battery/cycle_count"] = cycles.toString()
        return m
    }

    companion object {
        /** Not a real temperature (-100 degrees): "leave the temperature alone". */
        const val AUTO_TEMP = -1000
        const val TEMP_MIN_C10 = -200
        const val TEMP_MAX_C10 = 800
        const val MV_MIN = 3000
        const val MV_MAX = 5000
        const val MAH_MAX = 50_000
        const val CYCLES_MAX = 10_000
        /** Capacities offered as quick choices in the settings (mAh). */
        val MAH_PRESETS = listOf(1000, 1500, 2000, 2500, 3000, 3500, 4000, 4500, 5000, 6000, 7000, 10000)

        fun of(s: VmSettings) = BatterySpoof(
            tech = BatteryTech.parse(s.batteryTech),
            tempC10 = sanitizeTemp(s.batteryTempC10),
            mv = sanitizeMv(s.batteryMv),
            mah = s.batteryMah.takeIf { it in 1..MAH_MAX } ?: 0,
            cycles = sanitizeCycles(s.batteryCycles),
        )

        fun sanitizeTemp(c10: Int) = if (c10 in TEMP_MIN_C10..TEMP_MAX_C10) c10 else AUTO_TEMP
        fun sanitizeMv(mv: Int) = if (mv in MV_MIN..MV_MAX) mv else 0
        fun sanitizeCycles(n: Int) = if (n in 0..CYCLES_MAX) n else -1
    }
}

/** HDR types the guest's display claims (HWC2 hdr_type_t values 1..4). Only the claim: the picture is never tone mapped. */
enum class HdrSupport(val id: String, val label: String, val types: List<Int>) {
    HDR10("hdr10", "HDR10", listOf(2)),
    HLG("hlg", "HLG", listOf(3)),
    HDR10_HLG("hdr10_hlg", "HDR10 + HLG", listOf(2, 3)),
    HDR10_PLUS("hdr10plus", "HDR10+ (with HDR10, HLG)", listOf(2, 3, 4)),
    DOLBY("dolby", "Dolby Vision (with HDR10, HLG)", listOf(1, 2, 3)),
    ALL("all", "Dolby Vision, HDR10, HLG, HDR10+", listOf(1, 2, 3, 4));

    /** The value of ro.aemu.hdr: the type numbers, one digit each. */
    val propValue: String get() = types.joinToString("")

    companion object {
        fun parse(id: String): HdrSupport? = entries.firstOrNull { it.id == id }
    }
}

/**
 * The screen's physical size (VM settings > Hardware > Screen). The guest's pixel size is the "Resolution" setting; the
 * diagonal in inches turns it into the pixel density per inch the display reports (DisplayMetrics.xdpi / ydpi), which is
 * what apps divide the pixels by to get inches. The "Density" setting (ro.sf.lcd_density) is a separate thing and is untouched.
 */
object DisplaySpoof {
    const val DIAGONAL_MIN_10 = 20     // 2.0"
    const val DIAGONAL_MAX_10 = 300    // 30.0"

    fun sanitizeDiagonal10(d: Int) = if (d in DIAGONAL_MIN_10..DIAGONAL_MAX_10) d else 0

    fun diagonalText(d10: Int): String = "%d.%d\"".format(d10 / 10, d10 % 10)

    /** Physical pixels per inch times 1000 (the unit HWC reports), or 0 when the size is not set or the result is absurd. */
    fun dpiMilli(widthPx: Int, heightPx: Int, diagonal10: Int): Int {
        if (widthPx <= 0 || heightPx <= 0 || sanitizeDiagonal10(diagonal10) == 0) return 0
        val dpi = hypot(widthPx.toDouble(), heightPx.toDouble()) / (diagonal10 / 10.0)
        return if (dpi in 20.0..1500.0) (dpi * 1000).roundToInt() else 0
    }

    /** Width and height in millimetres for the same size (what a phone's spec sheet would say), in the screen's own aspect. */
    fun sizeMm(widthPx: Int, heightPx: Int, diagonal10: Int): Pair<Int, Int>? {
        if (widthPx <= 0 || heightPx <= 0 || sanitizeDiagonal10(diagonal10) == 0) return null
        val diagMm = diagonal10 / 10.0 * 25.4
        val d = hypot(widthPx.toDouble(), heightPx.toDouble())
        return (diagMm * widthPx / d).roundToInt() to (diagMm * heightPx / d).roundToInt()
    }

    /**
     * Properties for the guest. ro.aemu.dpi_x / ro.aemu.dpi_y are read by the engine's composers (native/hwcomposer,
     * native/hwchal) as the display's physical density; ro.aemu.hdr lists the HDR types they report. The SurfaceFlinger
     * property is what Android 8-9 and the display service look at before they ask for the HDR types.
     */
    fun props(widthPx: Int, heightPx: Int, diagonal10: Int, hdr: HdrSupport?, api: Int): Map<String, String> {
        val m = linkedMapOf<String, String>()
        val dpi = dpiMilli(widthPx, heightPx, diagonal10)
        if (dpi > 0) { m["ro.aemu.dpi_x"] = dpi.toString(); m["ro.aemu.dpi_y"] = dpi.toString() }
        // Display.HdrCapabilities exists from Android 7.0 (24); HDR display support in SurfaceFlinger from 8.0
        if (hdr != null && api >= 24) {
            m["ro.aemu.hdr"] = hdr.propValue
            if (api >= 26) m["ro.surface_flinger.has_HDR_display"] = "true"
        }
        return m
    }
}
