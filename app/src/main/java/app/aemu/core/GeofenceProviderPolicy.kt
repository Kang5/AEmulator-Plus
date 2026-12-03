package app.aemu.core

/**
 * Android 6 (and the other releases whose LocationManagerService binds a GeofenceProxy): system_server binds the service
 * that answers "com.android.location.service.GeofenceProvider" (Play services' location proxy) and, once connected, calls
 * IGeofenceProvider.setGeofenceHardware on it from its main looper. When Play services has no Chimera module config yet
 * (a first boot, or after the Play services data was reset or updated), the proxy answers with its NullBinder, the call
 * comes back as IllegalStateException("Service without Chimera impl"), nothing in GeofenceProxy catches it, and the
 * exception ends system_server ("FATAL EXCEPTION IN SYSTEM PROCESS: main"). The zygote kills itself after that and the
 * host only sees "zygote exited (code 137)".
 *
 * Without a service that answers the action, GeofenceProxy simply never connects, so the component is switched off in
 * the user's package restrictions while the system is down, and the system is started again.
 */
object GeofenceProviderPolicy {
    const val ACTION = "com.android.location.service.GeofenceProvider"
    const val PACKAGE = "com.google.android.gms"
    /** the proxy class named by Play services' own log line; used when that line is not in the log window */
    const val FALLBACK_COMPONENT = "com.google.android.location.internal.GoogleLocationManagerService"

    /** both marks are in the same system_server crash: the exception text and the frame that called the provider */
    const val CRASH_MARK = "Service without Chimera impl"
    const val CRASH_FRAME = "GeofenceProxy.setGeofenceHardwareInProviderLocked"

    fun crashed(log: String): Boolean = log.contains(CRASH_MARK) && log.contains(CRASH_FRAME)

    /**
     * The class Play services' ChimeraSrvcProxy reported as answering the geofence action with a NullBinder. In the raw
     * log device the tag and the message are separated by a NUL byte, in logcat text by ": ".
     */
    fun component(log: String): String? =
        Regex("ChimeraSrvcProxy[:\\u0000 ]+([\\w.$]+) returning NullBinder for action ${Regex.escape(ACTION)}")
            .findAll(log).lastOrNull()?.groupValues?.get(1)

    /**
     * Adds [component] to the <disabled-components> of [pkg] in a (text) package-restrictions.xml, and takes it out of
     * <enabled-components>. Returns the new text, or null when nothing had to change (or the file is not a restrictions file).
     */
    fun disable(xml: String, pkg: String, component: String): String? {
        val item = "<item name=\"$component\" />"
        val itemRe = Regex("[ \\t]*<item name=\"${Regex.escape(component)}\"\\s*/>[ \\t]*\\r?\\n?")
        val open = Regex("<pkg name=\"${Regex.escape(pkg)}\"([^>]*?)(/?)>").find(xml)
        if (open == null) {
            val end = xml.lastIndexOf("</package-restrictions>")
            if (end < 0) return null
            val block = "    <pkg name=\"$pkg\">\n        <disabled-components>\n            $item\n        </disabled-components>\n    </pkg>\n"
            return xml.substring(0, end) + block + xml.substring(end)
        }
        if (open.groupValues[2] == "/") {
            val rep = "<pkg name=\"$pkg\"${open.groupValues[1].trimEnd()}>\n        <disabled-components>\n            $item\n        </disabled-components>\n    </pkg>"
            return xml.replaceRange(open.range, rep)
        }
        val close = xml.indexOf("</pkg>", open.range.last)
        if (close < 0) return null
        var body = xml.substring(open.range.last + 1, close)
        val before = body
        val enabled = Regex("<enabled-components>(.*?)</enabled-components>", RegexOption.DOT_MATCHES_ALL).find(body)
        if (enabled != null) {
            val inner = enabled.groupValues[1].replace(itemRe, "")
            body = body.replaceRange(enabled.range, if (inner.isBlank()) "" else "<enabled-components>$inner</enabled-components>")
        }
        val disabled = Regex("<disabled-components>(.*?)</disabled-components>", RegexOption.DOT_MATCHES_ALL).find(body)
        if (disabled != null) {
            if (!itemRe.containsMatchIn(disabled.groupValues[1]))
                body = body.replaceRange(disabled.range, "<disabled-components>\n            $item${disabled.groupValues[1]}</disabled-components>")
        } else {
            body += "    <disabled-components>\n            $item\n        </disabled-components>\n    "
        }
        if (body == before) return null
        return xml.substring(0, open.range.last + 1) + body + xml.substring(close)
    }
}
