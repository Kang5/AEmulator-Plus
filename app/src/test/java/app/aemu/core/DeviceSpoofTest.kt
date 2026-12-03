package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.file.Files

class DeviceSpoofTest {
    @Test fun batteryDefaultsAreInactive() {
        assertFalse(BatterySpoof.of(VmSettings()).active)
        assertTrue(BatterySpoof().sysfs(50).isEmpty())
    }

    @Test fun batteryNodesCarryTheChosenValues() {
        val b = BatterySpoof(BatteryTech.LI_POLY, 365, 3870, 5000, 212)
        val m = b.sysfs(40)
        assertEquals("Li-poly", m["battery/technology"])
        assertEquals("365", m["battery/temp"]); assertEquals("365", m["battery/batt_temp"])
        assertEquals("3870000", m["battery/voltage_now"]); assertEquals("3870", m["battery/batt_vol"])
        assertEquals("5000000", m["battery/charge_full_design"]); assertEquals("5000000", m["battery/charge_full"])
        assertEquals("2000000", m["battery/charge_counter"])      // 40 % of 5000 mAh, in uAh
        assertEquals("212", m["battery/cycle_count"])
    }

    @Test fun batteryOnlyWritesWhatWasSet() {
        val m = BatterySpoof(cycles = 0).sysfs(100)
        assertEquals(setOf("battery/cycle_count"), m.keys)
        assertEquals("0", m["battery/cycle_count"])
    }

    @Test fun batterySettingsAreSanitized() {
        val s = VmSettings(batteryTech = "nope", batteryTempC10 = 5000, batteryMv = 12, batteryMah = -3, batteryCycles = 99999)
        val round = VmSettings.fromJson(s.toJson())
        assertEquals("", round.batteryTech)
        assertEquals(BatterySpoof.AUTO_TEMP, round.batteryTempC10)
        assertEquals(0, round.batteryMv); assertEquals(0, round.batteryMah); assertEquals(-1, round.batteryCycles)
        val good = VmSettings(batteryTech = "li-ion", batteryTempC10 = -50, batteryMv = 4100, batteryMah = 4500, batteryCycles = 0)
        val back = VmSettings.fromJson(good.toJson())
        assertEquals(good.batteryTech, back.batteryTech); assertEquals(-50, back.batteryTempC10)
        assertEquals(4100, back.batteryMv); assertEquals(4500, back.batteryMah); assertEquals(0, back.batteryCycles)
        assertTrue(BatterySpoof.of(back).active)
    }

    @Test fun oldSettingsFilesGetDefaults() {
        val old = VmSettings(batteryMah = 4000, screenDiagonal10 = 61, hdr = "hdr10").toJson().apply {
            remove("batteryMah"); remove("screenDiagonal10"); remove("hdr")
        }
        val s = VmSettings.fromJson(old)
        assertEquals(0, s.batteryMah); assertEquals(0, s.screenDiagonal10); assertEquals("", s.hdr)
    }

    @Test fun sysfsWriterAppliesAndRemovesTheSpoof() {
        val root = Files.createTempDirectory("battery-spoof").toFile()
        try {
            val spoof = BatterySpoof(BatteryTech.NIMH, 300, 3700, 3000, 5)
            HostBatteryState.from(50, 100, 3, 0)!!.writeSysfs(root, spoof)
            fun node(n: String) = root.resolve("sys/class/power_supply/battery/$n").readText().trim()
            assertEquals("NiMH", node("technology")); assertEquals("300", node("temp")); assertEquals("3700000", node("voltage_now"))
            assertEquals("3000000", node("charge_full_design")); assertEquals("1500000", node("charge_counter")); assertEquals("5", node("cycle_count"))
            // turned off again: the defaults come back
            HostBatteryState.from(50, 100, 3, 0)!!.writeSysfs(root, null)
            assertEquals("Li-ion", node("technology")); assertEquals("250", node("temp")); assertEquals("4200000", node("voltage_now"))
        } finally { root.deleteRecursively() }
    }

    @Test fun ueventsCarryTheTechnology() {
        val events = HostBatteryState.from(43, 100, 2, 1)!!.uevents("Li-poly").map { String(it) }
        assertTrue(events.any { "POWER_SUPPLY_TECHNOLOGY=Li-poly" in it })
    }

    @Test fun diagonalGivesPixelsPerInch() {
        // 1080x1920 is 2202.9 px along the diagonal: 5.0" -> 440.6 ppi
        assertEquals(440_581.0, DisplaySpoof.dpiMilli(1080, 1920, 50).toDouble(), 5.0)
        assertEquals(0, DisplaySpoof.dpiMilli(1080, 1920, 0))
        assertEquals(0, DisplaySpoof.dpiMilli(0, 1920, 50))
        assertEquals(0, DisplaySpoof.dpiMilli(1080, 1920, 5))      // below the 2" minimum: off
        val mm = DisplaySpoof.sizeMm(1080, 1920, 50)!!
        assertEquals(62, mm.first); assertEquals(111, mm.second)
    }

    @Test fun displayPropsOnlyWhenChosen() {
        assertTrue(DisplaySpoof.props(1080, 1920, 0, null, 30).isEmpty())
        val p = DisplaySpoof.props(1080, 1920, 61, HdrSupport.HDR10_PLUS, 30)
        assertEquals(p["ro.aemu.dpi_x"], p["ro.aemu.dpi_y"])
        assertEquals("234", p["ro.aemu.hdr"])
        assertEquals("true", p["ro.surface_flinger.has_HDR_display"])
        // Android 6 has no HDR display API: the claim is not made
        assertNull(DisplaySpoof.props(1080, 1920, 61, HdrSupport.HDR10, 23)["ro.aemu.hdr"])
    }

    @Test fun hdrTypesUseHwcNumbers() {
        assertEquals("2", HdrSupport.HDR10.propValue)
        assertEquals("123", HdrSupport.DOLBY.propValue)
        assertEquals("1234", HdrSupport.ALL.propValue)
        assertEquals(HdrSupport.HLG, HdrSupport.parse("hlg"))
        assertNull(HdrSupport.parse("sdr"))
    }

    @Test fun screenSettingsRoundTrip() {
        val s = VmSettings(screenDiagonal10 = 65, hdr = HdrSupport.DOLBY.id)
        val back = VmSettings.fromJson(s.toJson())
        assertEquals(65, back.screenDiagonal10); assertEquals("dolby", back.hdr)
        assertEquals(0, VmSettings.fromJson(VmSettings(screenDiagonal10 = 400).toJson()).screenDiagonal10)
    }

    @Test fun ramPropsCoverMoreNamesAndTheGeneration() {
        val p = RamSpoof.props(RamType.LPDDR4X)
        assertEquals("LPDDR4X", p["ro.boot.ddr_type"]); assertEquals("LPDDR4X", p["ro.vendor.dram_type"])
        assertEquals("4", p["ro.boot.ddr_generation"])
        assertTrue(RamSpoof.props(null).isEmpty())
    }
}
