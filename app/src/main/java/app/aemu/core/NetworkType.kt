/* Modified for AEmulator Super Plus, 2026-10-23: CDMA radio technologies. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import android.telephony.TelephonyManager

/**
 * Radio technology the fake modem reports to the guest: the values of ServiceState.RIL_RADIO_TECHNOLOGY_*, which is
 * what the status bar and TelephonyManager.getNetworkType() are derived from.
 *
 * Two families: GSM (2G ... LTE, the default modem) and CDMA (1xRTT, EV-DO, eHRPD; plus LTE on an LTE-on-CDMA device),
 * see [CdmaMode]. One stored value serves both; the modem maps what its family cannot report to a sensible neighbour.
 * Default is 2G: not every firmware copes with a 3G/4G registration state.
 */
object NetworkType {
    const val GPRS = 1
    const val EDGE = 2
    const val UMTS = 3
    const val ONE_X_RTT = 6
    const val EVDO_0 = 7
    const val EVDO_A = 8
    const val HSDPA = 9
    const val HSUPA = 10
    const val HSPA = 11
    const val EVDO_B = 12
    const val EHRPD = 13
    const val LTE = 14
    const val HSPAP = 15
    const val GSM = 16
    const val TD_SCDMA = 17
    const val LTE_CA = 19
    const val NR_NSA = 20
    internal const val MODERN_HAL_ASSET = "engines/radio-hal/vendor#bin#hw#android.hardware.radio@1.4-service.aemu"
    const val DEFAULT = EDGE
    const val DEFAULT_CDMA = ONE_X_RTT

    /**
     * [minApi]: HSPA+, eHRPD and LTE exist in the framework since 4.0; 2.3 throws on those values.
     * [gsm] / [cdma]: the families that offer it (LTE is in both, but a CDMA modem reports it only on an LTE-on-CDMA device).
     */
    data class Entry(val tech: Int, val label: String, val minApi: Int, val gsm: Boolean = true, val cdma: Boolean = false)

    val ALL = listOf(
        Entry(GSM, "2G · GSM", 35),
        Entry(GPRS, "2G · GPRS", 9),
        Entry(EDGE, "2G · EDGE", 9),
        Entry(UMTS, "3G · UMTS", 9),
        Entry(HSDPA, "3G · HSDPA", 9),
        Entry(HSUPA, "3G · HSUPA", 9),
        Entry(HSPA, "3G · HSPA", 9),
        Entry(HSPAP, "3.5G · HSPA+", 14),
        Entry(TD_SCDMA, "3G · TD-SCDMA", 35),
        Entry(ONE_X_RTT, "2G · 1xRTT", 9, gsm = false, cdma = true),
        Entry(EVDO_0, "3G · EV-DO rev. 0", 9, gsm = false, cdma = true),
        Entry(EVDO_A, "3G · EV-DO rev. A", 9, gsm = false, cdma = true),
        Entry(EVDO_B, "3G · EV-DO rev. B", 9, gsm = false, cdma = true),
        Entry(EHRPD, "3.5G · eHRPD", 14, gsm = false, cdma = true),
        Entry(LTE, "4G · LTE", 14, gsm = true, cdma = true),
        Entry(LTE_CA, "4G+ · LTE Advanced", 35),
        Entry(NR_NSA, "5G · NR (NSA)", 35),
    )

    /** What the picker offers: the GSM list, or with [cdma] the CDMA one (LTE only when [lteOnCdma]). */
    internal fun modernHalAvailable(ctx: android.content.Context, img: GuestImage): Boolean =
        img.api >= 35 && !img.arch.foreign && EngineAssets.exists(ctx, MODERN_HAL_ASSET)

    fun available(api: Int, cdma: Boolean = false, lteOnCdma: Boolean = false, modernHal: Boolean = false): List<Entry> =
        ALL.filter {
            api >= it.minApi && (it.minApi < 35 || modernHal) &&
                (if (cdma) it.cdma && (it.tech != LTE || lteOnCdma) else it.gsm)
        }

    fun preferredMode(tech: Int): Int = when (tech) {
        GSM, GPRS, EDGE -> 1
        LTE, LTE_CA -> 9
        TD_SCDMA -> 18
        NR_NSA -> 26
        else -> 0
    }

    fun preferredNetworkMask(tech: Int): Long {
        val gsm = TelephonyManager.NETWORK_TYPE_BITMASK_GSM or TelephonyManager.NETWORK_TYPE_BITMASK_GPRS or
            TelephonyManager.NETWORK_TYPE_BITMASK_EDGE
        val umts = gsm or TelephonyManager.NETWORK_TYPE_BITMASK_UMTS or TelephonyManager.NETWORK_TYPE_BITMASK_HSDPA or
            TelephonyManager.NETWORK_TYPE_BITMASK_HSUPA or TelephonyManager.NETWORK_TYPE_BITMASK_HSPA or
            TelephonyManager.NETWORK_TYPE_BITMASK_HSPAP
        val lte = umts or TelephonyManager.NETWORK_TYPE_BITMASK_LTE

        return when (tech) {
            GSM, GPRS, EDGE -> gsm
            TD_SCDMA -> umts or TelephonyManager.NETWORK_TYPE_BITMASK_TD_SCDMA
            LTE, LTE_CA -> lte
            NR_NSA -> lte or TelephonyManager.NETWORK_TYPE_BITMASK_NR
            else -> umts
        }
    }

    /** For persisted settings: a known value stays whatever the family, an unknown one → default. */
    fun normalize(tech: Int): Int = if (ALL.any { it.tech == tech }) tech else DEFAULT

    /**
     * The value the modem of this family and firmware can actually report.
     * GSM: unknown or CDMA-only → default; a GSM value the firmware's API level cannot represent → HSPA.
     * CDMA: unknown or GSM-only → 1xRTT; one the API level or the device cannot represent → EV-DO rev. A (eHRPD when LTE is not there).
     */
    fun sanitize(tech: Int, api: Int = Int.MAX_VALUE, cdma: Boolean = false, lteOnCdma: Boolean = false, modernHal: Boolean = false): Int {
        val e = ALL.firstOrNull { it.tech == tech }
        if (!cdma) return when {
            e == null || !e.gsm -> DEFAULT
            available(api, modernHal = modernHal).any { it.tech == tech } -> tech
            tech == GSM -> GPRS
            tech in LTE_CA..NR_NSA && api >= 14 -> LTE
            else -> HSPA
        }
        return when {
            e == null || !e.cdma -> DEFAULT_CDMA
            available(api, true, lteOnCdma).any { it.tech == tech } -> tech
            tech == LTE && api >= 14 -> EHRPD
            else -> EVDO_A
        }
    }

    fun label(tech: Int): String = ALL.firstOrNull { it.tech == tech }?.label ?: tech.toString()
}
