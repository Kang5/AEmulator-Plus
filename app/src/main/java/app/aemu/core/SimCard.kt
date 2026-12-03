/* AEmulator Super Plus, 2026-10-11: configurable fake SIM cards. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import app.aemu.R
import org.json.JSONObject

/**
 * One fake SIM card of the emulated modem ([RilStub]). Blank fields keep the old behaviour: operator code from the
 * firmware's apns-conf.xml, name "AEmulator", no phone number, identifiers derived from the operator code.
 */
data class SimCard(
    /** false = slot empty: the firmware shows "No SIM card" and has no mobile network */
    val present: Boolean = true,
    /** network / service provider name shown in the status bar and on the lock screen */
    val operator: String = "",
    /** mobile country code, 3 digits */
    val mcc: String = "",
    /** mobile network code, 2 or 3 digits */
    val mnc: String = "",
    /** own phone number (Settings > About phone > Status), digits with an optional leading + */
    val number: String = "",
    /** SIM serial; blank = generated from the operator code */
    val iccid: String = "",
) {
    fun toJson(): JSONObject = JSONObject().put("present", present).put("operator", operator).put("mcc", mcc)
        .put("mnc", mnc).put("number", number).put("iccid", iccid)

    companion object {
        const val DEFAULT_OPERATOR = "AEmulator"
        const val OPERATOR_MAX = 16          // EF_SPN holds 16 characters

        fun fromJson(o: JSONObject?): SimCard = if (o == null) SimCard() else SimCard(
            present = o.optBoolean("present", true),
            operator = cleanOperator(o.optString("operator", "")),
            mcc = cleanMcc(o.optString("mcc", "")),
            mnc = cleanMnc(o.optString("mnc", "")),
            number = cleanNumber(o.optString("number", "")),
            iccid = cleanIccid(o.optString("iccid", "")),
        )

        /** Printable characters only; GSM 7-bit is not required, EF_SPN falls back to UCS-2. */
        fun cleanOperator(v: String) = v.filter { !it.isISOControl() }.take(OPERATOR_MAX)
        fun cleanMcc(v: String) = v.filter(Char::isDigit).take(3)
        fun cleanMnc(v: String) = v.filter(Char::isDigit).take(3)
        fun cleanNumber(v: String): String {
            val digits = v.filter(Char::isDigit).take(15)
            return if (v.trimStart().startsWith("+") && digits.isNotEmpty()) "+$digits" else digits
        }
        fun cleanIccid(v: String) = v.filter(Char::isDigit).take(20)
        fun codeValid(mcc: String, mnc: String) = mcc.length == 3 && mnc.length in 2..3
    }
}

/** A real network, offered in the settings so the codes need not be typed. */
data class OperatorPreset(val country: String, val name: String, val mcc: String, val mnc: String)

object SimCards {
    private val COUNTRY_ISO = mapOf(
        "Portugal" to "PT", "Brasil" to "BR", "USA" to "US", "Canada" to "CA", "México" to "MX", "UK" to "GB", "España" to "ES",
        "France" to "FR", "Deutschland" to "DE", "Italia" to "IT", "Polska" to "PL", "Türkiye" to "TR", "Россия" to "RU",
        "Україна" to "UA", "India" to "IN", "Indonesia" to "ID", "日本" to "JP",
        "Sverige" to "SE", "Norge" to "NO", "Danmark" to "DK", "Suomi" to "FI", "Nederland" to "NL",
        "Belgium" to "BE", "Schweiz" to "CH", "Österreich" to "AT", "România" to "RO", "Ελλάδα" to "GR",
        "Australia" to "AU", "New Zealand" to "NZ", "中国" to "CN", "대한민국" to "KR", "Singapore" to "SG",
        "Philippines" to "PH", "South Africa" to "ZA", "Kenya" to "KE",
        "Ireland" to "IE", "Ísland" to "IS", "Česko" to "CZ", "Slovensko" to "SK", "Magyarország" to "HU",
        "Eesti" to "EE", "Latvija" to "LV", "Lietuva" to "LT", "Hrvatska" to "HR", "Slovenija" to "SI",
        "Србија" to "RS", "България" to "BG", "Argentina" to "AR", "Chile" to "CL", "Colombia" to "CO",
        "Perú" to "PE", "Ecuador" to "EC", "Uruguay" to "UY", "Costa Rica" to "CR", "Malaysia" to "MY",
        "ไทย" to "TH", "Việt Nam" to "VN", "台灣" to "TW", "香港" to "HK", "Bangladesh" to "BD",
        "Pakistan" to "PK", "नेपाल" to "NP", "Sri Lanka" to "LK", "Saudi Arabia" to "SA", "UAE" to "AE",
        "Qatar" to "QA", "Jordan" to "JO", "Egypt" to "EG", "Maroc" to "MA", "Tunisia" to "TN",
        "Nigeria" to "NG", "Ghana" to "GH", "Tanzania" to "TZ",
        "Luxembourg" to "LU", "Malta" to "MT", "Κύπρος" to "CY", "Moldova" to "MD", "С. Македонија" to "MK",
        "Bosna i Hercegovina" to "BA", "Crna Gora" to "ME", "Shqipëria" to "AL", "საქართველო" to "GE", "Հայաստան" to "AM",
        "Қазақстан" to "KZ", "Oʻzbekiston" to "UZ", "Lebanon" to "LB", "Oman" to "OM", "កម្ពុជា" to "KH",
        "Sénégal" to "SN", "Uganda" to "UG", "Rwanda" to "RW",
        "ایران" to "IR", "العراق" to "IQ", "Беларусь" to "BY", "Botswana" to "BW", "Монгол" to "MN",
        "Bolivia" to "BO", "Venezuela" to "VE", "Nicaragua" to "NI", "Honduras" to "HN",
    )

    /** Country of a preset in the language of the app, taken from the platform's own country names. */
    fun countryLabel(ctx: android.content.Context, p: OperatorPreset): String {
        if (p.country == "Emulator") return ctx.getString(R.string.sim_country_emulator)
        val iso = COUNTRY_ISO[p.country] ?: return p.country
        val locale = ctx.resources.configuration.locales[0]
        return java.util.Locale("", iso).getDisplayCountry(locale).ifBlank { p.country }
    }

    val PRESETS = listOf(
        OperatorPreset("Portugal", "MEO", "268", "06"), OperatorPreset("Portugal", "Vodafone P", "268", "01"),
        OperatorPreset("Portugal", "NOS", "268", "03"),
        OperatorPreset("Brasil", "Vivo", "724", "06"), OperatorPreset("Brasil", "Claro BR", "724", "05"),
        OperatorPreset("Brasil", "TIM BRASIL", "724", "02"), OperatorPreset("Brasil", "Oi", "724", "31"),
        OperatorPreset("USA", "AT&T", "310", "410"), OperatorPreset("USA", "T-Mobile", "310", "260"),
        OperatorPreset("USA", "Verizon", "311", "480"),
        OperatorPreset("Canada", "Rogers", "302", "720"), OperatorPreset("Canada", "Bell", "302", "610"),
        OperatorPreset("Canada", "TELUS", "302", "220"),
        OperatorPreset("México", "Telcel", "334", "020"),
        OperatorPreset("UK", "EE", "234", "30"), OperatorPreset("UK", "Vodafone UK", "234", "15"),
        OperatorPreset("UK", "O2 - UK", "234", "10"), OperatorPreset("UK", "3", "234", "20"),
        OperatorPreset("España", "Movistar", "214", "07"), OperatorPreset("España", "Vodafone ES", "214", "01"),
        OperatorPreset("España", "Orange", "214", "03"),
        OperatorPreset("España", "DIGI España", "214", "22"),
        OperatorPreset("España", "Yoigo", "214", "04"),
        OperatorPreset("France", "Orange F", "208", "01"), OperatorPreset("France", "SFR", "208", "10"),
        OperatorPreset("France", "Bouygues", "208", "20"), OperatorPreset("France", "Free", "208", "15"),
        OperatorPreset("Deutschland", "Telekom.de", "262", "01"), OperatorPreset("Deutschland", "Vodafone.de", "262", "02"),
        OperatorPreset("Deutschland", "o2 - de", "262", "03"),
        OperatorPreset("Deutschland", "1&1", "262", "23"),
        OperatorPreset("Italia", "TIM", "222", "01"), OperatorPreset("Italia", "Vodafone IT", "222", "10"),
        OperatorPreset("Italia", "WINDTRE", "222", "88"),
        OperatorPreset("Polska", "Orange PL", "260", "03"), OperatorPreset("Polska", "T-Mobile PL", "260", "02"),
        OperatorPreset("Polska", "Play", "260", "06"), OperatorPreset("Polska", "Plus", "260", "01"),
        OperatorPreset("Polska", "Aero2", "260", "17"),
        OperatorPreset("Polska", "Cyfrowy Polsat", "260", "12"),
        OperatorPreset("Polska", "Lycamobile PL", "260", "09"),
        OperatorPreset("Türkiye", "Turkcell", "286", "01"), OperatorPreset("Türkiye", "Vodafone TR", "286", "02"),
        OperatorPreset("Россия", "MTS RUS", "250", "01"), OperatorPreset("Россия", "MegaFon", "250", "02"),
        OperatorPreset("Россия", "Beeline", "250", "99"),
        OperatorPreset("Україна", "Kyivstar", "255", "03"), OperatorPreset("Україна", "Vodafone UA", "255", "01"),
        OperatorPreset("Україна", "Intertelecom", "255", "04"),
        OperatorPreset("Україна", "lifecell", "255", "06"),
        OperatorPreset("Україна", "TriMob", "255", "07"),
        OperatorPreset("India", "Airtel", "404", "10"), OperatorPreset("India", "Jio", "405", "857"),
        OperatorPreset("Indonesia", "Telkomsel", "510", "10"),
        OperatorPreset("日本", "NTT DOCOMO", "440", "10"), OperatorPreset("日本", "SoftBank", "440", "20"),
        OperatorPreset("Sverige", "Telia", "240", "01"),
        OperatorPreset("Sverige", "Tele2", "240", "07"),
        OperatorPreset("Sverige", "Telenor", "240", "08"),
        OperatorPreset("Sverige", "Tre", "240", "02"),
        OperatorPreset("Norge", "Telenor", "242", "01"),
        OperatorPreset("Norge", "Telia", "242", "02"),
        OperatorPreset("Norge", "ice", "242", "14"),
        OperatorPreset("Danmark", "TDC", "238", "01"),
        OperatorPreset("Danmark", "Telenor", "238", "02"),
        OperatorPreset("Suomi", "Elisa", "244", "05"),
        OperatorPreset("Suomi", "DNA", "244", "12"),
        OperatorPreset("Suomi", "Telia", "244", "91"),
        OperatorPreset("Nederland", "KPN", "204", "08"),
        OperatorPreset("Nederland", "Vodafone NL", "204", "04"),
        OperatorPreset("Nederland", "Odido", "204", "16"),
        OperatorPreset("Belgium", "Proximus", "206", "01"),
        OperatorPreset("Belgium", "Orange BE", "206", "10"),
        OperatorPreset("Belgium", "BASE", "206", "20"),
        OperatorPreset("Schweiz", "Swisscom", "228", "01"),
        OperatorPreset("Schweiz", "Sunrise", "228", "02"),
        OperatorPreset("Schweiz", "Salt", "228", "03"),
        OperatorPreset("Österreich", "A1", "232", "01"),
        OperatorPreset("Österreich", "Magenta", "232", "03"),
        OperatorPreset("Österreich", "Drei", "232", "05"),
        OperatorPreset("România", "Orange RO", "226", "10"),
        OperatorPreset("România", "Vodafone RO", "226", "01"),
        OperatorPreset("România", "DIGI Romania", "226", "05"),
        OperatorPreset("Ελλάδα", "COSMOTE", "202", "01"),
        OperatorPreset("Ελλάδα", "Vodafone GR", "202", "05"),
        OperatorPreset("Australia", "Telstra", "505", "01"),
        OperatorPreset("Australia", "Optus", "505", "02"),
        OperatorPreset("Australia", "Vodafone AU", "505", "03"),
        OperatorPreset("New Zealand", "Spark", "530", "05"),
        OperatorPreset("New Zealand", "One NZ", "530", "01"),
        OperatorPreset("中国", "China Mobile", "460", "00"),
        OperatorPreset("中国", "China Unicom", "460", "01"),
        OperatorPreset("中国", "China Telecom", "460", "03"),
        OperatorPreset("대한민국", "SK Telecom", "450", "05"),
        OperatorPreset("대한민국", "KT", "450", "08"),
        OperatorPreset("대한민국", "LG U+", "450", "06"),
        OperatorPreset("Singapore", "Singtel", "525", "01"),
        OperatorPreset("Singapore", "StarHub", "525", "05"),
        OperatorPreset("Singapore", "M1", "525", "03"),
        OperatorPreset("Singapore", "SIMBA", "525", "10"),
        OperatorPreset("Philippines", "Globe", "515", "02"),
        OperatorPreset("Philippines", "Smart", "515", "03"),
        OperatorPreset("Philippines", "DITO", "515", "66"),
        OperatorPreset("South Africa", "Vodacom", "655", "01"),
        OperatorPreset("South Africa", "MTN", "655", "10"),
        OperatorPreset("Kenya", "Safaricom", "639", "02"),
        OperatorPreset("Kenya", "Airtel Kenya", "639", "03"),
        OperatorPreset("Kenya", "Telkom Kenya", "639", "07"),
        OperatorPreset("Portugal", "DIGI Portugal", "268", "02"),
        OperatorPreset("Canada", "Freedom Mobile", "302", "490"),
        OperatorPreset("Canada", "Videotron", "302", "500"),
        OperatorPreset("Canada", "Eastlink", "302", "270"),
        OperatorPreset("Canada", "SaskTel", "302", "780"),
        OperatorPreset("Canada", "Tbaytel", "302", "680"),
        OperatorPreset("México", "AT&T Mexico", "334", "050"),
        OperatorPreset("México", "Movistar MX", "334", "030"),
        OperatorPreset("UK", "EE", "234", "33"),
        OperatorPreset("UK", "Lycamobile UK", "234", "26"),
        OperatorPreset("Italia", "Iliad", "222", "50"),
        OperatorPreset("Italia", "Fastweb", "222", "08"),
        OperatorPreset("Italia", "Kena Mobile", "222", "07"),
        OperatorPreset("India", "BSNL", "404", "38"),
        OperatorPreset("India", "Vi", "404", "20"),
        OperatorPreset("Indonesia", "Indosat", "510", "01"),
        OperatorPreset("Indonesia", "XL", "510", "11"),
        OperatorPreset("Indonesia", "Smartfren", "510", "09"),
        OperatorPreset("Indonesia", "Tri Indonesia", "510", "89"),
        OperatorPreset("日本", "au", "440", "50"),
        OperatorPreset("日本", "Rakuten Mobile", "440", "11"),
        OperatorPreset("New Zealand", "2degrees", "530", "24"),
        OperatorPreset("Ireland", "Vodafone IE", "272", "01"),
        OperatorPreset("Ireland", "Three Ireland", "272", "05"),
        OperatorPreset("Ísland", "Síminn", "274", "01"),
        OperatorPreset("Ísland", "Nova", "274", "11"),
        OperatorPreset("Česko", "T-Mobile CZ", "230", "01"),
        OperatorPreset("Česko", "O2 CZ", "230", "02"),
        OperatorPreset("Česko", "Vodafone CZ", "230", "03"),
        OperatorPreset("Slovensko", "Orange SK", "231", "01"),
        OperatorPreset("Slovensko", "Telekom SK", "231", "02"),
        OperatorPreset("Slovensko", "O2 Slovakia", "231", "06"),
        OperatorPreset("Magyarország", "Magyar Telekom", "216", "30"),
        OperatorPreset("Magyarország", "Yettel HU", "216", "01"),
        OperatorPreset("Eesti", "Telia Eesti", "248", "01"),
        OperatorPreset("Eesti", "Elisa Eesti", "248", "02"),
        OperatorPreset("Eesti", "Tele2 Eesti", "248", "03"),
        OperatorPreset("Latvija", "LMT", "247", "01"),
        OperatorPreset("Latvija", "Tele2 LV", "247", "02"),
        OperatorPreset("Latvija", "Bite Latvija", "247", "05"),
        OperatorPreset("Lietuva", "Telia Lietuva", "246", "01"),
        OperatorPreset("Lietuva", "Bite Lietuva", "246", "02"),
        OperatorPreset("Lietuva", "Tele2 LT", "246", "03"),
        OperatorPreset("Hrvatska", "Hrvatski Telekom", "219", "01"),
        OperatorPreset("Hrvatska", "A1 Hrvatska", "219", "10"),
        OperatorPreset("Slovenija", "Telekom SI", "293", "41"),
        OperatorPreset("Slovenija", "A1 Slovenija", "293", "40"),
        OperatorPreset("Србија", "mts", "220", "03"),
        OperatorPreset("Србија", "Yettel RS", "220", "01"),
        OperatorPreset("Србија", "A1 Srbija", "220", "05"),
        OperatorPreset("България", "A1 Bulgaria", "284", "01"),
        OperatorPreset("България", "Yettel BG", "284", "05"),
        OperatorPreset("България", "Vivacom", "284", "03"),
        OperatorPreset("Argentina", "Personal", "722", "34"),
        OperatorPreset("Argentina", "Claro AR", "722", "310"),
        OperatorPreset("Chile", "Entel Chile", "730", "01"),
        OperatorPreset("Chile", "Movistar Chile", "730", "02"),
        OperatorPreset("Chile", "WOM Chile", "730", "09"),
        OperatorPreset("Colombia", "Claro Colombia", "732", "101"),
        OperatorPreset("Colombia", "Movistar CO", "732", "123"),
        OperatorPreset("Perú", "Claro Peru", "716", "10"),
        OperatorPreset("Perú", "Entel Peru", "716", "17"),
        OperatorPreset("Perú", "Bitel", "716", "15"),
        OperatorPreset("Perú", "Movistar Peru", "716", "06"),
        OperatorPreset("Ecuador", "Claro Ecuador", "740", "01"),
        OperatorPreset("Ecuador", "Movistar EC", "740", "00"),
        OperatorPreset("Uruguay", "Antel", "748", "01"),
        OperatorPreset("Uruguay", "Movistar UY", "748", "07"),
        OperatorPreset("Costa Rica", "Kölbi", "712", "01"),
        OperatorPreset("Costa Rica", "Claro CR", "712", "03"),
        OperatorPreset("Costa Rica", "Liberty CR", "712", "04"),
        OperatorPreset("Malaysia", "Maxis", "502", "12"),
        OperatorPreset("Malaysia", "U Mobile", "502", "18"),
        OperatorPreset("Malaysia", "Yes 5G", "502", "152"),
        OperatorPreset("Malaysia", "CelcomDigi", "502", "16"),
        OperatorPreset("Malaysia", "unifi mobile", "502", "153"),
        OperatorPreset("ไทย", "AIS", "520", "03"),
        OperatorPreset("ไทย", "TrueMove H", "520", "04"),
        OperatorPreset("ไทย", "dtac", "520", "05"),
        OperatorPreset("Việt Nam", "Viettel", "452", "04"),
        OperatorPreset("Việt Nam", "VinaPhone", "452", "02"),
        OperatorPreset("Việt Nam", "MobiFone", "452", "01"),
        OperatorPreset("台灣", "Chunghwa Telecom", "466", "92"),
        OperatorPreset("台灣", "Far EasTone", "466", "01"),
        OperatorPreset("台灣", "Taiwan Mobile", "466", "97"),
        OperatorPreset("香港", "csl", "454", "00"),
        OperatorPreset("香港", "SmarTone", "454", "06"),
        OperatorPreset("香港", "CMHK", "454", "12"),
        OperatorPreset("Bangladesh", "Grameenphone", "470", "01"),
        OperatorPreset("Bangladesh", "Robi", "470", "02"),
        OperatorPreset("Bangladesh", "Banglalink", "470", "03"),
        OperatorPreset("Pakistan", "Jazz", "410", "01"),
        OperatorPreset("Pakistan", "Zong", "410", "04"),
        OperatorPreset("Pakistan", "Ufone", "410", "03"),
        OperatorPreset("नेपाल", "Nepal Telecom", "429", "01"),
        OperatorPreset("नेपाल", "Ncell", "429", "02"),
        OperatorPreset("Sri Lanka", "Dialog", "413", "02"),
        OperatorPreset("Sri Lanka", "Mobitel", "413", "01"),
        OperatorPreset("Saudi Arabia", "stc", "420", "01"),
        OperatorPreset("Saudi Arabia", "Mobily", "420", "03"),
        OperatorPreset("Saudi Arabia", "Zain SA", "420", "04"),
        OperatorPreset("UAE", "e& UAE", "424", "02"),
        OperatorPreset("UAE", "du", "424", "03"),
        OperatorPreset("Türkiye", "Türk Telekom", "286", "03"),
        OperatorPreset("Qatar", "Ooredoo Qatar", "427", "01"),
        OperatorPreset("Qatar", "Vodafone Qatar", "427", "02"),
        OperatorPreset("Jordan", "Zain Jordan", "416", "01"),
        OperatorPreset("Jordan", "Orange Jordan", "416", "77"),
        OperatorPreset("Egypt", "Orange Egypt", "602", "01"),
        OperatorPreset("Egypt", "Vodafone Egypt", "602", "02"),
        OperatorPreset("Egypt", "WE", "602", "04"),
        OperatorPreset("Maroc", "Maroc Telecom", "604", "01"),
        OperatorPreset("Maroc", "Orange Maroc", "604", "00"),
        OperatorPreset("Maroc", "inwi", "604", "02"),
        OperatorPreset("Tunisia", "Orange Tunisia", "605", "01"),
        OperatorPreset("Tunisia", "Tunisie Telecom", "605", "02"),
        OperatorPreset("Tunisia", "Ooredoo Tunisia", "605", "03"),
        OperatorPreset("Nigeria", "Airtel Nigeria", "621", "20"),
        OperatorPreset("Nigeria", "MTN Nigeria", "621", "30"),
        OperatorPreset("Nigeria", "Glo", "621", "50"),
        OperatorPreset("Ghana", "MTN Ghana", "620", "01"),
        OperatorPreset("Ghana", "Telecel Ghana", "620", "02"),
        OperatorPreset("Tanzania", "Vodacom TZ", "640", "04"),
        OperatorPreset("Tanzania", "Airtel Tanzania", "640", "05"),
        OperatorPreset("Luxembourg", "POST", "270", "01"),
        OperatorPreset("Luxembourg", "Tango", "270", "77"),
        OperatorPreset("Luxembourg", "Orange LU", "270", "99"),
        OperatorPreset("Malta", "Epic Malta", "278", "01"),
        OperatorPreset("Malta", "GO", "278", "21"),
        OperatorPreset("Malta", "Melita", "278", "77"),
        OperatorPreset("Κύπρος", "Cyta", "280", "01"),
        OperatorPreset("Κύπρος", "Epic Cyprus", "280", "10"),
        OperatorPreset("Moldova", "Orange Moldova", "259", "01"),
        OperatorPreset("Moldova", "Moldcell", "259", "02"),
        OperatorPreset("С. Македонија", "Telekom MK", "294", "01"),
        OperatorPreset("С. Македонија", "A1 Macedonia", "294", "03"),
        OperatorPreset("Bosna i Hercegovina", "BH Telecom", "218", "90"),
        OperatorPreset("Bosna i Hercegovina", "HT Eronet", "218", "03"),
        OperatorPreset("Bosna i Hercegovina", "m:tel BiH", "218", "05"),
        OperatorPreset("Crna Gora", "One Montenegro", "297", "01"),
        OperatorPreset("Crna Gora", "Telekom ME", "297", "02"),
        OperatorPreset("Crna Gora", "m:tel ME", "297", "03"),
        OperatorPreset("Shqipëria", "One Albania", "276", "01"),
        OperatorPreset("Shqipëria", "Vodafone AL", "276", "02"),
        OperatorPreset("საქართველო", "Silknet", "282", "01"),
        OperatorPreset("საქართველო", "Magti", "282", "02"),
        OperatorPreset("საქართველო", "Cellfie", "282", "04"),
        OperatorPreset("Հայաստան", "Team Telecom", "283", "01"),
        OperatorPreset("Հայաստան", "Viva Armenia", "283", "05"),
        OperatorPreset("Հայաստան", "Ucom", "283", "10"),
        OperatorPreset("Қазақстан", "Beeline KZ", "401", "01"),
        OperatorPreset("Қазақстан", "Kcell", "401", "02"),
        OperatorPreset("Қазақстан", "Tele2 KZ", "401", "77"),
        OperatorPreset("Oʻzbekiston", "Beeline UZ", "434", "04"),
        OperatorPreset("Oʻzbekiston", "Ucell", "434", "05"),
        OperatorPreset("Oʻzbekiston", "Mobiuz", "434", "07"),
        OperatorPreset("Lebanon", "Alfa", "415", "01"),
        OperatorPreset("Lebanon", "touch", "415", "03"),
        OperatorPreset("Oman", "Omantel", "422", "02"),
        OperatorPreset("Oman", "Ooredoo Oman", "422", "03"),
        OperatorPreset("Oman", "Vodafone Oman", "422", "06"),
        OperatorPreset("កម្ពុជា", "Cellcard", "456", "01"),
        OperatorPreset("កម្ពុជា", "Smart Axiata", "456", "06"),
        OperatorPreset("កម្ពុជា", "Metfone", "456", "08"),
        OperatorPreset("Sénégal", "Orange Senegal", "608", "01"),
        OperatorPreset("Sénégal", "Yas Senegal", "608", "02"),
        OperatorPreset("Sénégal", "Expresso", "608", "03"),
        OperatorPreset("Uganda", "Airtel Uganda", "641", "01"),
        OperatorPreset("Uganda", "MTN Uganda", "641", "10"),
        OperatorPreset("Rwanda", "MTN Rwanda", "635", "10"),
        OperatorPreset("Rwanda", "Airtel Rwanda", "635", "17"),
        OperatorPreset("ایران", "MCI", "432", "11"),
        OperatorPreset("ایران", "Irancell", "432", "35"),
        OperatorPreset("ایران", "Rightel", "432", "20"),
        OperatorPreset("ایران", "Shatel Mobile", "432", "08"),
        OperatorPreset("العراق", "Asiacell", "418", "05"),
        OperatorPreset("العراق", "Zain Iraq", "418", "20"),
        OperatorPreset("العراق", "Korek", "418", "40"),
        OperatorPreset("Беларусь", "A1 Belarus", "257", "01"),
        OperatorPreset("Беларусь", "MTS Belarus", "257", "02"),
        OperatorPreset("Беларусь", "life:)", "257", "04"),
        OperatorPreset("Botswana", "Mascom", "652", "01"),
        OperatorPreset("Botswana", "Orange Botswana", "652", "02"),
        OperatorPreset("Botswana", "BTC Mobile", "652", "04"),
        OperatorPreset("Монгол", "Mobicom", "428", "99"),
        OperatorPreset("Монгол", "Unitel", "428", "88"),
        OperatorPreset("Монгол", "Skytel", "428", "91"),
        OperatorPreset("Монгол", "G-Mobile", "428", "98"),
        OperatorPreset("Bolivia", "Viva Bolivia", "736", "01"),
        OperatorPreset("Bolivia", "Entel Bolivia", "736", "02"),
        OperatorPreset("Bolivia", "Tigo Bolivia", "736", "03"),
        OperatorPreset("Venezuela", "Digitel", "734", "02"),
        OperatorPreset("Venezuela", "Movistar VE", "734", "04"),
        OperatorPreset("Venezuela", "Movilnet", "734", "06"),
        OperatorPreset("Nicaragua", "Claro Nicaragua", "710", "21"),
        OperatorPreset("Nicaragua", "Tigo Nicaragua", "710", "30"),
        OperatorPreset("Honduras", "Claro Honduras", "708", "001"),
        OperatorPreset("Honduras", "Tigo Honduras", "708", "002"),
        OperatorPreset("Emulator", "Android", "310", "260"),
    )

    /** What the modem reports for [sim]: blank fields resolved against the firmware ([fallback] = apns-conf operator). */
    data class Resolved(val operator: String, val mcc: String, val mnc: String, val number: String, val iccid: String, val imsi: String)

    fun resolve(sim: SimCard, fallback: Pair<String, String>, slot: Int = 0): Resolved {
        val (mcc, mnc) = if (SimCard.codeValid(sim.mcc, sim.mnc)) sim.mcc to sim.mnc else fallback
        val operator = sim.operator.ifBlank {
            if (SimCard.codeValid(sim.mcc, sim.mnc)) PRESETS.firstOrNull { it.mcc == mcc && it.mnc == mnc }?.name ?: SimCard.DEFAULT_OPERATOR
            else SimCard.DEFAULT_OPERATOR
        }
        // subscriber number part of the IMSI: from the phone number when there is one, so it stays stable per SIM
        val msinLen = 15 - mcc.length - mnc.length
        val digits = sim.number.filter(Char::isDigit)
        // untouched first SIM: exactly the identifiers the modem always reported, so existing VMs see no SIM change
        val legacy = slot == 0 && digits.isEmpty() && !SimCard.codeValid(sim.mcc, sim.mnc)
        val msin = when {
            digits.isNotEmpty() -> digits.takeLast(msinLen).padStart(msinLen, '0')
            else -> ("$slot" + "123456789").take(msinLen).let { if (slot == 0) "0123456789".take(msinLen) else it }
        }
        val iccid = sim.iccid.ifBlank { if (legacy) LegacySimIo.ICCID else iccidFor(mcc, mnc, msin) }
        return Resolved(operator, mcc, mnc, sim.number, iccid, mcc + mnc + msin)
    }

    /** 19-digit ICCID: 89 (telecom), country digits from the MCC, issuer from the MNC, account, Luhn check digit. */
    fun iccidFor(mcc: String, mnc: String, msin: String): String {
        val body = ("89" + mcc + mnc.padStart(3, '0') + msin).take(18).padEnd(18, '0')
        return body + luhn(body)
    }

    fun luhn(digits: String): Int {
        var sum = 0
        digits.reversed().forEachIndexed { i, c ->
            var d = c - '0'
            if (i % 2 == 0) { d *= 2; if (d > 9) d -= 9 }
            sum += d
        }
        return (10 - sum % 10) % 10
    }

    // ------------------------------------------------------------------ SIM elementary files (TS 51.011 / 31.102)

    /** EF_SPN (6F46): display condition + 16 bytes of name, GSM 7-bit default alphabet (UCS-2 if the name needs it). */
    fun efSpn(name: String): ByteArray {
        val out = ByteArray(17) { 0xff.toByte() }
        out[0] = 0                                        // show the SPN; the registered network name is optional
        val gsm = name.all { it.code in 0x20..0x7e && it !in "[]{}\\^~|`" }
        if (gsm) name.take(16).forEachIndexed { i, c -> out[1 + i] = (if (c == '@') 0 else if (c == '$') 2 else if (c == '_') 0x11 else c.code).toByte() }
        else {
            out[1] = 0x80.toByte()                        // UCS-2, big endian
            val b = name.take(7).toByteArray(Charsets.UTF_16BE)
            b.copyInto(out, 2)
        }
        return out
    }

    const val MSISDN_RECORD = 28                          // 14 bytes alpha id + 14 bytes number

    /** EF_MSISDN (6F40) record: alpha id "My number", BCD number (international when it starts with +). */
    fun efMsisdn(number: String): ByteArray {
        val r = ByteArray(MSISDN_RECORD) { 0xff.toByte() }
        "Mobile".forEachIndexed { i, c -> r[i] = c.code.toByte() }
        val digits = number.filter(Char::isDigit).take(20)
        if (digits.isEmpty()) return r
        val bcd = bcd(digits)
        r[14] = (1 + bcd.size).toByte()                   // TON/NPI byte + number bytes
        r[15] = if (number.startsWith("+")) 0x91.toByte() else 0x81.toByte()
        bcd.copyInto(r, 16)
        return r
    }

    /** EF_AD (6FAD): normal operation, length of the MNC in the IMSI. */
    fun efAd(mnc: String) = byteArrayOf(0, 0, 0, mnc.length.toByte())

    /** EF_ICCID (2FE2): nibble-swapped BCD, F padded. */
    fun efIccid(iccid: String): ByteArray = bcd(iccid.padEnd(20, 'F').take(20)).copyOf(10)

    /** semi-octets, nibbles swapped, F padded */
    private fun bcd(d: String): ByteArray {
        val s = if (d.length % 2 == 1) d + "F" else d
        return ByteArray(s.length / 2) { i ->
            val lo = s[2 * i].digitToInt(16); val hi = s[2 * i + 1].digitToInt(16)
            ((hi shl 4) or lo).toByte()
        }
    }
}
