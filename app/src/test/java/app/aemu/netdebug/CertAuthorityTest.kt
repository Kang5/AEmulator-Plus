/* Added for AEmulator Plus, 2026-12-03: the HTTP debugger. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.netdebug

import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

class CertAuthorityTest {
    private val dayMs = 24L * 60 * 60 * 1000

    private fun withCa(block: (CertAuthority) -> Unit) {
        val dir = Files.createTempDirectory("certauth").toFile()
        try { block(CertAuthority.loadOrCreate(dir)) } finally { dir.deleteRecursively() }
    }

    /** Chrome, Cronet and WebView refuse a leaf valid for more than 398 days (net::ERR_CERT_VALIDITY_TOO_LONG) */
    @Test fun aLeafForAModernClientIsValidForLessThan398Days() = withCa { ca ->
        val c = ca.leaf("www.example.com").chain[0]
        val days = (c.notAfter.time - c.notBefore.time) / dayMs
        assertTrue("leaf valid for $days days", days in 300..398)
    }

    @Test fun aLeafForAModernClientIsValidNowAndWithSlackForAGuestClockThatRunsBehind() = withCa { ca ->
        val c = ca.leaf("www.example.com").chain[0]
        val now = System.currentTimeMillis()
        assertTrue("not yet valid", c.notBefore.time <= now - 7 * dayMs)
        assertTrue("already expired", c.notAfter.time >= now + 300 * dayMs)
        c.checkValidity()
    }

    @Test fun aLeafForATls10ClientKeepsTheWideWindow() = withCa { ca ->
        val c = ca.leaf("www.example.com", legacy = true).chain[0]
        assertTrue(c.notBefore.time <= 0L + 366 * dayMs)               // 1970
        assertTrue(c.notAfter.time >= 2_460_000_000_000L)              // 2047 or later
    }

    @Test fun theTwoKindsAreSeparateAndBothChainToTheCa() = withCa { ca ->
        val modern = ca.leaf("a.example.com"); val legacy = ca.leaf("a.example.com", legacy = true)
        assertNotSame(modern, legacy)
        assertNotEquals(modern.chain[0].notAfter, legacy.chain[0].notAfter)
        for (l in listOf(modern, legacy)) {
            l.chain[0].verify(ca.caCert.publicKey)
            assertEquals(ca.caCert, l.chain[1])
        }
    }

    @Test fun theCaItselfIsStillValidForever() = withCa { ca ->
        assertTrue(ca.caCert.notBefore.time <= 0L + 366 * dayMs)
        assertTrue(ca.caCert.notAfter.time >= 2_460_000_000_000L)
    }
}
