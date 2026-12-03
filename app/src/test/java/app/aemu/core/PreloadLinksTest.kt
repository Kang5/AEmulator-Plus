package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.nio.file.Files

class PreloadLinksTest {
    @get:Rule val tmp = TemporaryFolder()

    private fun link(root: File, rel: String, target: String) {
        val f = File(root, rel).apply { parentFile!!.mkdirs() }
        Files.createSymbolicLink(f.toPath(), java.nio.file.Paths.get(target))
    }

    @Test fun targetsIntoPreload() {
        assertTrue(PreloadLinks.pointsIntoPreload("../../preload/symlink/system/app/X.apk"))
        assertTrue(PreloadLinks.pointsIntoPreload("/preload/symlink/system/app/X.apk"))
        assertTrue(PreloadLinks.pointsIntoPreload("preload/x"))
        assertFalse(PreloadLinks.pointsIntoPreload("../priv-app/X.apk"))
        assertFalse(PreloadLinks.pointsIntoPreload("../../data/preload/x"))
        assertFalse(PreloadLinks.pointsIntoPreload(""))
    }

    @Test fun emptyPreloadLeavesEveryLinkDangling() {
        val root = tmp.newFolder("root")
        File(root, "preload").mkdirs()
        link(root, "system/app/SecSettingsProvider.apk", "../../preload/symlink/system/app/SecSettingsProvider.apk")
        link(root, "system/app/SecSettings.apk", "../../preload/symlink/system/app/SecSettings.apk")
        File(root, "system/app/TasksProvider.apk").writeText("apk") // a real file: not a link, not counted
        link(root, "system/app/Alias.apk", "TasksProvider.apk")      // a link elsewhere: not counted
        val r = PreloadLinks.scan(root)
        assertEquals(2, r.total); assertEquals(2, r.dangling); assertTrue(r.broken)
        assertEquals(setOf("SecSettingsProvider.apk", "SecSettings.apk"), r.sample.toSet())
        assertTrue(PreloadLinks.describe(r)!!.contains("hidden.img"))
    }

    @Test fun importedPreloadResolvesTheLinks() {
        val root = tmp.newFolder("root")
        link(root, "system/app/SecSettingsProvider.apk", "../../preload/symlink/system/app/SecSettingsProvider.apk")
        File(root, "preload/symlink/system/app").mkdirs()
        File(root, "preload/symlink/system/app/SecSettingsProvider.apk").writeText("apk")
        val r = PreloadLinks.scan(root)
        assertEquals(1, r.total); assertEquals(0, r.dangling); assertFalse(r.broken)
        assertNull(PreloadLinks.describe(r))
    }

    @Test fun treeWithoutSamsungLinksIsQuiet() {
        val root = tmp.newFolder("root")
        File(root, "system/app").mkdirs()
        assertEquals(0, PreloadLinks.scan(root).total)
        assertEquals(0, PreloadLinks.scan(File(root, "nothing")).total)
    }
}
