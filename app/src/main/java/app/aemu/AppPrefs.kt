/* Modified for AEmulator Sunset, 2026-10-03: cross-process display options.
 * Modified for AEmulator Plus, 2026-10-12: Holo navigation bar flag for VM themes (merged from Super Plus).
 * Modified for AEmulator Plus, 2026-11-01: stored library arrangement. GPL-3.0. */
package app.aemu

import android.content.Context
import android.content.res.Configuration
import app.aemu.core.VmSettings
import java.util.Locale

/** Настройки самого приложения (не отдельной системы): язык, тема, умолчания для новых систем. */
object AppPrefs {
    private const val FILE = "app"

    /** Языки интерфейса: код BCP-47 → самоназвание. Пустой код — как в системе. */
    val LANGUAGES = listOf(
        "" to "",
        "en" to "English",
        // Western Europe
        "de" to "Deutsch",
        "fr" to "Français",
        "es" to "Español",
        "pt-BR" to "Português (Brasil)",
        "pt-PT" to "Português (Portugal)",
        "it" to "Italiano",
        "nl" to "Nederlands",
        "sv" to "Svenska",
        "nb" to "Norsk bokmål",
        "da" to "Dansk",
        "fi" to "Suomi",
        "is" to "Íslenska",
        "ga" to "Gaeilge",
        // Baltic
        "et" to "Eesti",
        "lv" to "Latviešu",
        "lt" to "Lietuvių",
        // Eastern Europe
        "pl" to "Polski",
        "cs" to "Čeština",
        "sk" to "Slovenčina",
        "hu" to "Magyar",
        "ro" to "Română",
        "bg" to "Български",
        "el" to "Ελληνικά",
        "hr" to "Hrvatski",
        "sl" to "Slovenščina",
        "mk" to "Македонски",
        "bs" to "Bosanski",
        "sr" to "Српски",
        "sq" to "Shqip",
        "cnr" to "Crnogorski",
        "ru" to "Русский",
        "uk" to "Українська",
        "be" to "Беларуская",
        // Caucasus
        "hy" to "Հայերեն",
        "ka" to "ქართული",
        "az" to "Azərbaycanca",
        // Central Asia
        "kk" to "Қазақша",
        "uz" to "Oʻzbekcha",
        "ky" to "Кыргызча",
        "tg" to "Тоҷикӣ",
        "tk" to "Türkmençe",
        // South and Southeast Asia
        "hi" to "हिन्दी",
        "bn" to "বাংলা",
        "ur" to "اردو",
        "id" to "Bahasa Indonesia",
        "ms" to "Bahasa Melayu",
        "fil" to "Filipino",
        "vi" to "Tiếng Việt",
        "th" to "ไทย",
        "my" to "မြန်မာ",
        // East Asia
        "zh-CN" to "简体中文",
        "zh-TW" to "繁體中文",
        "ja" to "日本語",
        "ko" to "한국어",
        // Middle East
        "tr" to "Türkçe",
        "ar" to "العربية",
        "fa" to "فارسی",
        "he" to "עברית",
    )

    const val THEME_SYSTEM = 0
    const val THEME_LIGHT = 1
    const val THEME_DARK = 2

    /** The skin editor's mini-tutorial opens by itself the first time only. */
    fun skinHelpSeen(ctx: Context): Boolean = sp(ctx).getBoolean("skin_help_seen", false)
    fun setSkinHelpSeen(ctx: Context) { sp(ctx).edit().putBoolean("skin_help_seen", true).apply() }

    private fun sp(ctx: Context) = ctx.applicationContext.getSharedPreferences(FILE, Context.MODE_PRIVATE)

    fun prefs(ctx: Context) = sp(ctx)

    /** [holoNavbar] (Super Plus): the Android 4.x Holo bar - curved back arrow, Holo-blue press glow; implies the flat black bar of [sunsetNavbar]. */
    data class HostUiOptions(val cutoutBarrier: Boolean = false, val sunsetNavbar: Boolean = true,
        val tabletNavbarRotation: Boolean = true, val holoNavbar: Boolean = false)
    // The VM runs in another process: read an atomic file on resume, not cached SharedPreferences.
    fun hostUiOptions(ctx: Context): HostUiOptions = runCatching {
        val file = android.util.AtomicFile(java.io.File(ctx.filesDir, "host-ui.json"))
        val json = org.json.JSONObject(file.openRead().bufferedReader().use { it.readText() })
        HostUiOptions(json.optBoolean("cutoutBarrier", false), json.optBoolean("sunsetNavbar", true),
            json.optBoolean("tabletNavbarRotation", true), json.optBoolean("holoNavbar", false))
    }.getOrDefault(HostUiOptions())

    fun setHostUiOptions(ctx: Context, options: HostUiOptions) {
        val file = android.util.AtomicFile(java.io.File(ctx.filesDir, "host-ui.json"))
        val stream = file.startWrite()
        try {
            stream.write(org.json.JSONObject().put("cutoutBarrier", options.cutoutBarrier)
                .put("sunsetNavbar", options.sunsetNavbar).put("tabletNavbarRotation", options.tabletNavbarRotation).put("holoNavbar", options.holoNavbar)
                .toString().toByteArray(Charsets.UTF_8))
            file.finishWrite(stream)
        } catch (error: Throwable) { file.failWrite(stream); throw error }
    }

    /**
     * Added for AEmulator Plus, 2026-11-12: the machine windows' tab bar is hidden (full screen, under the camera cut-out).
     * Each machine runs in a process of its own, so this is an atomic file read on resume, like [hostUiOptions].
     */
    fun tabBarHidden(ctx: Context): Boolean = runCatching {
        val file = android.util.AtomicFile(java.io.File(ctx.filesDir, "tab-bar-hidden"))
        file.openRead().bufferedReader().use { it.readText().trim() == "1" }
    }.getOrDefault(false)

    fun setTabBarHidden(ctx: Context, hidden: Boolean) {
        val file = android.util.AtomicFile(java.io.File(ctx.filesDir, "tab-bar-hidden"))
        val stream = file.startWrite()
        try {
            stream.write((if (hidden) "1" else "0").toByteArray(Charsets.UTF_8))
            file.finishWrite(stream)
        } catch (error: Throwable) { file.failWrite(stream); throw error }
    }

    fun language(ctx: Context): String = sp(ctx).getString("lang", "") ?: ""
    fun setLanguage(ctx: Context, tag: String) = sp(ctx).edit().putString("lang", tag).apply()

    fun theme(ctx: Context): Int = sp(ctx).getInt("theme", THEME_SYSTEM)
    fun setTheme(ctx: Context, v: Int) = sp(ctx).edit().putInt("theme", v).apply()

    /** Custom accent color (ARGB) chosen with the color picker; 0 = use the built-in Sunset palette. */
    fun accentColor(ctx: Context): Int = sp(ctx).getInt("accent_color", 0)
    fun setAccentColor(ctx: Context, argb: Int) = sp(ctx).edit().putInt("accent_color", argb).apply()

    fun dynamicColor(ctx: Context): Boolean = sp(ctx).getBoolean("dynamic", true)
    fun setDynamicColor(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("dynamic", v).apply()

    /** "Never remind again" for the Android phantom process killer warning. */
    fun phantomWarningDisabled(ctx: Context): Boolean = sp(ctx).getBoolean("phantom_warning_never", false)
    fun setPhantomWarningDisabled(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("phantom_warning_never", v).apply()

    fun autoCheckUpdates(ctx: Context): Boolean = sp(ctx).getBoolean("auto_check_updates", true)
    fun setAutoCheckUpdates(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("auto_check_updates", v).apply()

    /** Library shown as the 3D phone carousel instead of the card list. Off by default. */
    fun library3d(ctx: Context): Boolean = sp(ctx).getBoolean("library_3d", false)
    fun setLibrary3d(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("library_3d", v).apply()

    /** New grid home screen (default) instead of the classic card list. */
    fun newHome(ctx: Context): Boolean = sp(ctx).getBoolean("new_home", true)
    fun setNewHome(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("new_home", v).apply()

    /**
     * Built-in file browser (plain file access, sorting by name / date / size, several files at once) instead of the
     * system's document picker. On by default; the browser itself offers the system picker as a way out.
     */
    fun builtinBrowser(ctx: Context): Boolean = sp(ctx).getBoolean("builtin_browser", true)
    fun setBuiltinBrowser(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("builtin_browser", v).apply()

    /** The built-in browser's sort order: "name", "date" (default) or "size"; [browserSortAsc] is its direction. */
    fun browserSort(ctx: Context): String = sp(ctx).getString("browser_sort", "date") ?: "date"
    fun browserSortAsc(ctx: Context): Boolean = sp(ctx).getBoolean("browser_sort_asc", false)
    fun setBrowserSort(ctx: Context, key: String, asc: Boolean) =
        sp(ctx).edit().putString("browser_sort", key).putBoolean("browser_sort_asc", asc).apply()
    fun browserHidden(ctx: Context): Boolean = sp(ctx).getBoolean("browser_hidden", false)
    fun setBrowserHidden(ctx: Context, v: Boolean) = sp(ctx).edit().putBoolean("browser_hidden", v).apply()
    /** Folder the built-in browser was last in (null: the list of storages). */
    fun browserDir(ctx: Context): String? = sp(ctx).getString("browser_dir", null)
    fun setBrowserDir(ctx: Context, path: String?) = sp(ctx).edit().putString("browser_dir", path).apply()

    /** The user's arrangement of the library (order and folders) as JSON; null until something is arranged. */
    fun libraryLayout(ctx: Context): String? = sp(ctx).getString("library_layout", null)
    fun setLibraryLayout(ctx: Context, json: String) = sp(ctx).edit().putString("library_layout", json).apply()

    fun lastUpdateCheck(ctx: Context): Long = sp(ctx).getLong("last_update_check", 0L)
    fun setLastUpdateCheck(ctx: Context, v: Long) = sp(ctx).edit().putLong("last_update_check", v).apply()

    /** Умолчания, которые получает только что импортированная система. */
    fun defaults(ctx: Context): VmSettings {
        val p = sp(ctx)
        val d = VmSettings()
        return d.copy(
            gpu = p.getBoolean("def_gpu", d.gpu),
            vulkan = p.getBoolean("def_vulkan", d.vulkan),
            jit = p.getBoolean("def_jit", d.jit),
            netProxy = p.getBoolean("def_proxy", d.netProxy),
            showNavBar = p.getBoolean("def_nav", d.showNavBar),
            navButtons = p.getString("def_nav_buttons", d.navButtons) ?: d.navButtons,
            trackball = p.getBoolean("def_trackball", false),
            trackballDpad = p.getBoolean("def_trackball_dpad", false),
            trackballStepDp = p.getInt("def_trackball_step", 18).coerceIn(4, 48),
            mouse = p.getBoolean("def_mouse", p.getBoolean("def_mouse_keyboard", false)),
            keyboard = p.getBoolean("def_keyboard", p.getBoolean("def_mouse_keyboard", false)),
            keypad = p.getBoolean("def_keypad", false),
            spen = p.getBoolean("def_spen", false),
            keepScreenOn = p.getBoolean("def_awake", d.keepScreenOn),
            showLed = p.getBoolean("def_led", d.showLed),
        )
    }

    fun setDefaults(ctx: Context, s: VmSettings) = sp(ctx).edit()
        .putBoolean("def_gpu", s.gpu).putBoolean("def_vulkan", s.vulkan).putBoolean("def_jit", s.jit).putBoolean("def_proxy", s.netProxy)
        .putBoolean("def_nav", s.showNavBar).putBoolean("def_awake", s.keepScreenOn).putBoolean("def_led", s.showLed)
        .putString("def_nav_buttons", s.navButtons).putBoolean("def_trackball", s.trackball)
        .putBoolean("def_trackball_dpad", s.trackballDpad).putInt("def_trackball_step", s.trackballStepDp)
        .putBoolean("def_mouse", s.mouse).putBoolean("def_keyboard", s.keyboard).putBoolean("def_keypad", s.keypad).putBoolean("def_spen", s.spen).apply()

    /** Контекст с выбранным языком — для attachBaseContext каждой активности. */
    /**
     * Language and theme of the app applied to an activity's resources. The theme goes into the night bits of
     * uiMode: values-night (window background), isSystemInDarkTheme and enableEdgeToEdge's status bar icons then
     * follow the app's choice — before, a dark app theme on a light system kept a white window background and dark,
     * invisible status bar icons.
     */
    fun wrap(base: Context): Context {
        val tag = language(base)
        val night = when (theme(base)) {
            THEME_LIGHT -> Configuration.UI_MODE_NIGHT_NO
            THEME_DARK -> Configuration.UI_MODE_NIGHT_YES
            else -> -1
        }
        if (tag.isEmpty() && night < 0) return base
        val cfg = Configuration(base.resources.configuration)
        if (tag.isNotEmpty()) {
            val loc = Locale.forLanguageTag(tag)
            Locale.setDefault(loc)
            cfg.setLocale(loc)
            cfg.setLayoutDirection(loc)
        }
        if (night >= 0) cfg.uiMode = (cfg.uiMode and Configuration.UI_MODE_NIGHT_MASK.inv()) or night
        return base.createConfigurationContext(cfg)
    }
}
