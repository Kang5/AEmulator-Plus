package app.aemu.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class BootAnimLayerTest {
    private val stuck = """
Visible layers (count = 3)
+ Layer 0x41b800 (Keyguard)
      layerStack=   0, z=   131000, pos=(0,0), size=( 540, 960)
+ Layer 0x4167e8 (StatusBar)
      layerStack=   0, z=   161000, pos=(0,0), size=( 540,  38)
+ Layer 0x40cfd8 (BootAnimation)
      layerStack=   0, z=1073741824, pos=(0,0), size=( 540, 960)
   type=0, hwcId=0, layerStack=0, ( 540x 960), ANativeWindow=0x40aec0
"""

    @Test fun detectsDeadBootAnimOnTop() {
        assertEquals(listOf("Keyguard", "StatusBar", "BootAnimation"), BootAnimLayer.visibleLayers(stuck))
        assertTrue(BootAnimLayer.topIsBootAnim(stuck))
    }

    @Test fun normalTopLayer() {
        assertFalse(BootAnimLayer.topIsBootAnim(stuck.replace("BootAnimation", "NavigationBar")))
    }

    @Test fun emptyDump() { assertFalse(BootAnimLayer.topIsBootAnim("")) }

    private fun dumpWith(detail: String) = """
Visible layers (count = 2)
+ Layer 0x41b800 (com.android.launcher3/com.android.launcher3.Launcher)
      Region visibleRegion (this=0x1, count=1)
        [  0,   0, 720, 1280]
+ Layer 0x40cfd8 (BootAnimation)
$detail
"""

    @Test fun deadLayerWithEmptyVisibleRegionIsNotDrawn() {
        val d = dumpWith("""      Region visibleRegion (this=0x2, count=1)
        [  0,   0,   0,   0]
      layerStack=   0, z=1073741824, pos=(0,0), size=( 720,1280), isOpaque=1, alpha=0xff, flags=0x00000002""")
        assertTrue(BootAnimLayer.topIsBootAnim(d))
        assertEquals(false, BootAnimLayer.coverage(BootAnimLayer.layers(d).last()).covers)
    }

    @Test fun hiddenAlphaAndNoBufferAreNotDrawn() {
        for (line in listOf("alpha=0x00, flags=0x00000002", "alpha=0xff, flags=0x00000001",
                "alpha=0xff, flags=0x00000002\n      format= 1, activeBuffer=[   0x   0:   0,  0]")) {
            val d = dumpWith("      layerStack=   0, z=1, size=( 720,1280), $line")
            assertEquals(line, false, BootAnimLayer.coverage(BootAnimLayer.layers(d).last()).covers)
        }
    }

    @Test fun realCoveringLayerIsDrawn() {
        val d = dumpWith("""      Region visibleRegion (this=0x2, count=1)
        [  0,   0, 720, 1280]
      layerStack=   0, z=1073741824, size=( 720,1280), alpha=0xff, flags=0x00000002
      format= 1, activeBuffer=[ 720x1280: 720,  1]""")
        assertEquals(true, BootAnimLayer.coverage(BootAnimLayer.layers(d).last()).covers)
    }

    @Test fun unknownFormatCannotTell() {
        assertEquals(null, BootAnimLayer.coverage(BootAnimLayer.layers(stuck.replace("size=( 540, 960)", "")).last()
            .let { BootAnimLayer.Layer(it.name, "") }).covers)
    }
}
