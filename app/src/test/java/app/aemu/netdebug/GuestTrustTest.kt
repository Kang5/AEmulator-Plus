/* Added for AEmulator Plus, 2026-12-01: the HTTP debugger. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.netdebug

import java.io.File
import java.nio.file.Files
import java.nio.file.attribute.PosixFilePermission
import org.junit.Assert.*
import org.junit.Test

class GuestTrustTest {
    private fun othersCanRead(f: File) = PosixFilePermission.OTHERS_READ in Files.getPosixFilePermissions(f.toPath())
    private fun othersCanSearch(f: File) = PosixFilePermission.OTHERS_EXECUTE in Files.getPosixFilePermissions(f.toPath())

    @Test fun caFileIsReadableByTheGuestsOtherUids() {
        val root = Files.createTempDirectory("guesttrust").toFile()
        try {
            File(root, "system/etc/security").mkdirs()
            val ca = CertAuthority.loadOrCreate(File(root, "ca"))
            val done = GuestTrust.install(root, ca)
            val f = File(root, "system/etc/security/cacerts/" + ca.trustFileName)
            assertTrue(done.any { it.endsWith(ca.trustFileName) })
            assertTrue(f.isFile)
            assertTrue("guest apps (not root) must be able to read the CA", othersCanRead(f))
            assertTrue(othersCanRead(f.parentFile) && othersCanSearch(f.parentFile))
        } finally { root.deleteRecursively() }
    }

    @Test fun anUnreadableFileFromAnEarlierBuildIsOpenedAgain() {
        val root = Files.createTempDirectory("guesttrust").toFile()
        try {
            File(root, "system/etc/security").mkdirs()
            val ca = CertAuthority.loadOrCreate(File(root, "ca"))
            GuestTrust.install(root, ca)
            val f = File(root, "system/etc/security/cacerts/" + ca.trustFileName)
            f.setReadable(false, false); f.setReadable(true, true)       // 0600, content unchanged
            assertFalse(othersCanRead(f))
            GuestTrust.install(root, ca)
            assertTrue(othersCanRead(f))
        } finally { root.deleteRecursively() }
    }

    @Test fun ctLogListsAreSetAsideWhileTheDebuggerIsOnAndPutBackAfterwards() {
        val root = Files.createTempDirectory("guesttrust").toFile()
        try {
            File(root, "system/etc/security").mkdirs()
            val lists = listOf("data/misc/keychain/ct/v1/current/log_list.json", "data/misc/keychain/ct/v3/current/log_list.ctfb", "apex/com.android.conscrypt/etc/ct/log_list.json")
            for (rel in lists) File(root, rel).apply { parentFile.mkdirs(); writeText("list") }
            val ca = CertAuthority.loadOrCreate(File(root, "ca"))
            GuestTrust.install(root, ca)
            for (rel in lists) {
                assertFalse("$rel must be gone while the debugger is on", File(root, rel).exists())
                assertTrue(File(root, "$rel.aemu-ct-off").isFile)
            }
            GuestTrust.uninstall(root, ca)
            for (rel in lists) {
                assertTrue("$rel must be back", File(root, rel).isFile)
                assertFalse(File(root, "$rel.aemu-ct-off").exists())
            }
        } finally { root.deleteRecursively() }
    }
}
