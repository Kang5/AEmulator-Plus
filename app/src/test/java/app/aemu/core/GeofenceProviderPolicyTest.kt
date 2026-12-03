package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class GeofenceProviderPolicyTest {
    private val gms = GeofenceProviderPolicy.PACKAGE
    private val cls = "com.google.android.location.internal.GoogleLocationManagerService"

    @Test fun recognisesTheSystemServerCrash() {
        val log = "E AndroidRuntime: *** FATAL EXCEPTION IN SYSTEM PROCESS: main\n" +
            "java.lang.IllegalStateException: Service without Chimera impl\n" +
            "\tat android.location.IGeofenceProvider\$Stub\$Proxy.setGeofenceHardware(IGeofenceProvider.java:85)\n" +
            "\tat com.android.server.location.GeofenceProxy.setGeofenceHardwareInProviderLocked(GeofenceProxy.java:123)\n"
        assertTrue(GeofenceProviderPolicy.crashed(log))
        // the same exception text in SystemUI (shared connectivity) is not this crash
        assertFalse(GeofenceProviderPolicy.crashed("java.lang.IllegalStateException: Service without Chimera impl\n\tat SharedConnectivityManager"))
    }

    @Test fun findsTheProxyClassInTextAndRawLogs() {
        val text = "I ChimeraSrvcProxy: $cls returning NullBinder for action ${GeofenceProviderPolicy.ACTION}"
        assertEquals(cls, GeofenceProviderPolicy.component(text))
        val raw = "\u0004ChimeraSrvcProxy\u0000$cls returning NullBinder for action ${GeofenceProviderPolicy.ACTION}\u0000"
        assertEquals(cls, GeofenceProviderPolicy.component(raw))
        assertNull(GeofenceProviderPolicy.component("I ChimeraSrvcProxy: x.Y returning NullBinder for action other.ACTION"))
    }

    @Test fun addsAnEntryWhenThePackageHasNone() {
        val xml = "<?xml version='1.0'?>\n<package-restrictions>\n    <pkg name=\"com.other\" enabled=\"2\" />\n</package-restrictions>\n"
        val out = GeofenceProviderPolicy.disable(xml, gms, cls)!!
        assertTrue(out.contains("<pkg name=\"$gms\">"))
        assertTrue(out.contains("<item name=\"$cls\" />"))
        assertTrue(out.trimEnd().endsWith("</package-restrictions>"))
        assertTrue(out.contains("<pkg name=\"com.other\" enabled=\"2\" />"))
    }

    @Test fun opensASelfClosingEntryAndKeepsItsAttributes() {
        val xml = "<package-restrictions>\n    <pkg name=\"$gms\" ceDataInode=\"123\" />\n</package-restrictions>\n"
        val out = GeofenceProviderPolicy.disable(xml, gms, cls)!!
        assertTrue(out.contains("<pkg name=\"$gms\" ceDataInode=\"123\">"))
        assertTrue(out.contains("</pkg>"))
        assertFalse(out.contains("\" />\n        <disabled"))
    }

    @Test fun joinsAnExistingDisabledList() {
        val xml = "<package-restrictions>\n    <pkg name=\"$gms\">\n        <disabled-components>\n            <item name=\"a.B\" />\n        </disabled-components>\n    </pkg>\n</package-restrictions>\n"
        val out = GeofenceProviderPolicy.disable(xml, gms, cls)!!
        assertTrue(out.contains("<item name=\"a.B\" />"))
        assertTrue(out.contains("<item name=\"$cls\" />"))
        assertEquals(1, Regex("<disabled-components>").findAll(out).count())
    }

    @Test fun addsAListToAnEntryWithOnlyOtherChildren() {
        val xml = "<package-restrictions>\n    <pkg name=\"$gms\" enabled=\"1\">\n        <enabled-components>\n            <item name=\"$cls\" />\n        </enabled-components>\n    </pkg>\n</package-restrictions>\n"
        val out = GeofenceProviderPolicy.disable(xml, gms, cls)!!
        assertFalse(out.substringAfter("<enabled-components>", "").substringBefore("</enabled-components>").contains(cls))
        assertTrue(out.substringAfter("<disabled-components>").substringBefore("</disabled-components>").contains(cls))
    }

    @Test fun doesNothingWhenAlreadyDisabledAndLeavesOtherPackagesAlone() {
        val xml = "<package-restrictions>\n    <pkg name=\"$gms\">\n        <disabled-components>\n            <item name=\"$cls\" />\n        </disabled-components>\n    </pkg>\n    <pkg name=\"com.other\">\n        <disabled-components>\n            <item name=\"x.Y\" />\n        </disabled-components>\n    </pkg>\n</package-restrictions>\n"
        assertNull(GeofenceProviderPolicy.disable(xml, gms, cls))
        val out = GeofenceProviderPolicy.disable(xml, "com.other", cls)!!
        assertTrue(out.substringAfter("name=\"$gms\"").substringBefore("</pkg>").contains(cls))
        assertTrue(out.substringAfter("name=\"com.other\"").contains("x.Y"))
    }

    @Test fun refusesAFileThatIsNotARestrictionsFile() {
        assertNull(GeofenceProviderPolicy.disable("<packages></packages>", gms, cls))
    }
}
