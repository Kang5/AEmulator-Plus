package app.aemu.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.os.SystemClock

import android.view.MotionEvent
import android.view.View
import app.aemu.core.InputService
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.MappedByteBuffer
import java.nio.channels.FileChannel

/**
 * Слой поверх экрана гостя: принимает касания и переводит их в координаты гостя.
 * В режиме GPU-моста (KK; arm64 с мостом GLES, пока кадры идут с GPU) прозрачен — кадр рисует мост в SurfaceView под ним.
 * В программном режиме (GB или без GPU) сам показывает fb0: отображает файл в память
 * и копирует в RGB565-битмап только когда кадр изменился.
 */
class GuestScreen(ctx: Context, val w: Int, val h: Int) : View(ctx) {
    var input: InputService? = null
    /** A fully round display (see SkinCutoutView): a touch that starts in the corners, outside the largest circle of the screen, lands on the bezel and is not the guest's. */
    @Volatile var roundTouch = false
    var fb: File? = null
    var framebufferPage: File? = null
    var hostRefreshRate: (() -> Float)? = null
    @Volatile var passthrough = false
        set(v) { field = v; postInvalidate() }
    /** Added for AEmulator Plus (2026-11-19): the screen was set up for the in-app GPU bridge (KK engine, API < 21). The bridge is only
     *  really there when GuestVm.glUp started it; when the standalone glserverd serves the guest instead (a VM that reports a GPU,
     *  Mali) nothing draws into the SurfaceView, so this view has to show fb0 itself (see VmActivity, the passthrough sync). */
    @Volatile var bridgeMode = false
    @Volatile var fps = 0f
        private set
    /** frames this screen has shown since the view started, by either path (the testers compare it with the guest's count) */
    @Volatile var shown = 0L
        private set
    @Volatile var rings = 0L
        private set
    /** the count of frames the GLES bridge put on the screen itself (GlHost.presented); while it moves, this view is clear */
    var direct: (() -> Long)? = null
    private var directSeen = 0L
    private var directAt = 0L
    private var directFrames = 0L
    var pages = 1
    /** Broadcom V3D firmware: SurfaceFlinger pans between several pages of fb0 (the file holds 4 here); count them from the file size and follow the page written last */
    var autoPages = false
    /** pixel format of fb0: 0 = RGB565, 1 = RGBA/RGBX_8888, 2 = BGRA_8888 (TWRP); a change remaps the file */
    @Volatile var format = 0
        set(v) {
            if (field == v) return
            field = v
            mappedIno = -1
            poke()
        }
    /** Samsung 2.x boot logo only: start as RGB565 (what the guest's fb0 reports) and switch to BGRA_8888, two pages, the moment the guest
     *  writes into the area behind the first 16-bit page, which a 16-bit picture never touches. Bytes already there when the logo
     *  starts (an earlier run's) are the baseline, not a verdict. */
    @Volatile var logoAuto = false
        set(v) { field = v; logoBase = -1L; logoCheckAt = 0L }
    private var logoBase = -1L
    private var logoCheckAt = 0L
    private val pageHash = LongArray(8)
    /** the sampled words of page pg are all equal: the page holds a pure clear (the first job of a frame), not a picture */
    private val pageFlat = BooleanArray(8)
    private var shownFlat = true
    private var panMode = false
    private var lastChanged = 0
    private var postSeen = 0
    /** the menu entry "Screen mode" picks how a V3D firmware's frames are shown: 0 = the page that changed last, at once; 1 = the page the
     *  last job drew in, once the job count has been still for a moment and no job runs (2 is kept as an alias); 3 = show it as soon as it is not black. Default 1. */
    @Volatile var fbMode = 1
    private var traceBusy = 0
    private var traceSeq = 0
    private var traceLines = 0
    private var flashes = 0
    private var prevAvg = -1
    private val traceBuf = StringBuilder()
    private var postOff = 0
    private var lastMove = 0L
    private var unsettledSince = 0L
    private val postBuf = java.nio.ByteBuffer.allocate(16).order(java.nio.ByteOrder.LITTLE_ENDIAN)
    private var argb: IntArray? = null
    private var page = 0
    val shownPage: Int get() = page

    private var bmp: Bitmap? = null
    private var buf: MappedByteBuffer? = null
    private var framebufferPageBuffer: ByteBuffer? = null
    private var raf: RandomAccessFile? = null
    private var mappedIno = 0L
    private var lastHash = 0L
    private var ringSeen = 0L
    private var countSeen = 0
    private var changed = 0L
    private var changedAt = 0L
    private data class FrameSample(
        val endMs: Long,
        val durationMs: Long,
        val gpu: Long,
        val framebuffer: Long,
        val hostHz: Float?,
    )
    private val frameSamples = ArrayDeque<FrameSample>(30)
    private var sampleStart = 0L
    private var sampleShown = 0L
    private var sampleGpu = 0L
    private var gpuShown = 0L
    private var quiet = 0
    @Volatile private var live = false
    private val gate = Object()
    private companion object { const val POST_MAGIC = 0x31544f50; const val SETTLE_MS = 10L; const val SETTLE_MAX_MS = 50L; const val BUSY_MAX_MS = 400L; const val BLACK_HOLD_MS = 150L; const val FLAT_HOLD_MS = 500L }
    private val paint = Paint().apply { isFilterBitmap = true }
    private val dst = Rect()

    fun start() {
        if (live) return
        live = true
        Thread({
            while (live) {
                val before = rings

                runCatching { tick() }
                sampleFrames()
                synchronized(gate) {
                    if (before == rings) runCatching {
                        gate.wait(if (quiet > 30 || (passthrough && direct != null)) 16L else 5L)
                    }
                }
            }
        }, "guest-fb").apply { isDaemon = true; start() }
    }

    fun stop() { live = false }

    fun frameTiming(): String = synchronized(frameSamples) {
        buildString {
            appendLine("end_uptime_ms duration_ms gpu_frames_submitted framebuffer_updates phone_display_mode_hz")
            for (sample in frameSamples) {
                appendLine("${sample.endMs} ${sample.durationMs} ${sample.gpu} ${sample.framebuffer} ${sample.hostHz ?: "unknown"}")
            }
        }
    }

    private fun sampleFrames() {
        val now = SystemClock.uptimeMillis()
        val duration = now - sampleStart
        if (sampleStart != 0L && duration < 1000) return
        if (sampleStart != 0L) {
            val gpu = gpuShown - sampleGpu
            val framebuffer = shown - sampleShown - gpu
            val sample = FrameSample(now, duration, gpu, framebuffer, runCatching { hostRefreshRate?.invoke() }.getOrNull())
            synchronized(frameSamples) {
                if (frameSamples.size == 30) frameSamples.removeFirst()
                frameSamples.addLast(sample)
            }
        }
        sampleStart = now
        sampleShown = shown
        sampleGpu = gpuShown
    }

    /** Copy of the last frame shown from fb0 (software path); null in GPU passthrough or before the first frame. */
    fun snapshot(): Bitmap? = if (passthrough) null else bmp?.copy(Bitmap.Config.ARGB_8888, false)

    fun poke() { quiet = 0; synchronized(gate) { gate.notifyAll() } }

    fun framePosted() {
        synchronized(gate) {
            rings++
            quiet = 0
            gate.notifyAll()
        }
    }

    private fun tick() {
        val d = direct
        if (d != null) {
            val n = d()
            val now = SystemClock.elapsedRealtime()
            if (n < directSeen) { directSeen = n; passthrough = false; lastHash = 0 }      // (the guest started again)
            else if (n != directSeen) {
                directFrames += n - directSeen
                gpuShown += n - directSeen
                shown += n - directSeen
                directSeen = n
                countSeen = fbCount()
                if (!passthrough) { passthrough = true; directFrames = 0; directAt = now }
                if (now - directAt > 1000) { fps = directFrames * 1000f / (now - directAt); directFrames = 0; directAt = now; android.util.Log.d("aemu-screen", "gpu %.1f fps".format(fps)) }
            } else if (passthrough) {
                if (now - directAt > 1000) { fps = 0f; directAt = now }
                // the composer went back to fb0 (a frame the GPU does not have): this view shows it again
                if (fbCount() != countSeen) { passthrough = false; lastHash = 0 }
            }
        }
        if (passthrough) return
        val f = fb ?: return
        if (logoAuto && format == 0) detectLogoFormat(f)
        val pixels = w.toLong() * h * (if (format == 0) 2 else 4)
        if (buf != null) {
            val ino = runCatching { android.system.Os.stat(f.absolutePath).st_ino }.getOrDefault(0L)
            if (ino != mappedIno || mappedIno == -1L) { runCatching { raf?.close() }; raf = null; buf = null; bmp = null; lastHash = 0 }
        }
        if (buf == null) {
            if (!f.isFile || f.length() < pixels) return
            raf = RandomAccessFile(f, "r")
            if (autoPages && pages == 1 && f.length() >= pixels * 2) pages = (f.length() / pixels).toInt().coerceIn(2, 8)
            // (the engine's hwcomposer counts its frames in the first word after the page)
            val span = if (pages >= 2 && f.length() >= pixels * pages) pixels * pages else if (pages >= 2 && f.length() >= pixels * 2) pixels * 2 else if (f.length() >= pixels + 8) pixels + 8 else pixels
            buf = raf!!.channel.map(FileChannel.MapMode.READ_ONLY, 0, span)
            mappedIno = runCatching { android.system.Os.stat(f.absolutePath).st_ino }.getOrDefault(0L)
            bmp = Bitmap.createBitmap(w, h, if (format == 0) Bitmap.Config.RGB_565 else Bitmap.Config.ARGB_8888)
        }
        val b = buf ?: return
        val bitmap = bmp ?: return
        val two = pages >= 2 && b.capacity() >= pixels * 2
        val pageCount = if (two) (b.capacity() / pixels).toInt().coerceIn(2, 8) else 1
        val postedPage = if (two) recoveryPage(pageCount) else null
        if (postedPage != null) {
            page = postedPage
        } else if (two) {
            // several pages: follow the one whose content changed most recently
            val n = pageCount
            for (pg in 0 until n) {
                var hh = 0L
                var j = (pg * pixels).toInt()
                val end = j + pixels.toInt() - 4 - (if (pg == n - 1) 16 else 0)
                val w0 = b.getInt(j)
                var flat = true
                while (j <= end) { val wv = b.getInt(j); hh = 31 * hh + wv; if (wv != w0) flat = false; j += 2048 }
                pageFlat[pg] = flat
                if (hh != pageHash[pg]) { pageHash[pg] = hh; lastChanged = pg; if (!panMode || fbMode == 0) page = pg }
            }
            if (autoPages) {
                // V3D firmware: the shim leaves a record at the end of fb0 after every job {render target offset, job count}. A frame is
                // several jobs, so the page is shown once the count has stopped rising (SETTLE_MS) or, for a stream that never stops,
                // after SETTLE_MAX_MS. Without a record (older shim) the page that changed last is shown at once, as before.
                val r = if (fbMode == 0) null else postRecord(f)
                if (r != null && fbMode == 3) {
                    // The first job of a frame clears the whole page to black and the compose job fills it in tens of milliseconds later
                    // (translation is slow): those black frames are what flashed. Show the page the last job drew in as soon as it has
                    // anything in it; an all-black page is kept off the screen unless no job has run for BLACK_HOLD_MS (a really black screen).
                    panMode = true
                    val t = System.currentTimeMillis()
                    traceBusy = r.third; traceSeq = r.second
                    if (r.second != postSeen || r.third != 0) { postSeen = r.second; lastMove = t }
                    page = (r.first.toLong() / pixels).toInt().coerceIn(0, n - 1)
                    if (pageHash[page] == 0L && (t - lastMove < BLACK_HOLD_MS || r.third != 0)) { quiet++; return }
                } else if (r != null) {
                    panMode = true
                    val t = System.currentTimeMillis()
                    val busy = r.third != 0      // modes 1 and 2 alike: a page is never shown while a job is still drawing into it
                    traceBusy = r.third; traceSeq = r.second
                    if (r.second != postSeen || busy) { postSeen = r.second; postOff = r.first; lastMove = t; if (unsettledSince == 0L) unsettledSince = t }
                    if (unsettledSince == 0L) { quiet++; return }
                    // while a job runs the page may hold the cleared or half composed frame: wait for it (long jobs are normal under
                    // translation); the longer cap only guards against a record left busy by a process that died mid-job
                    if (t - lastMove < SETTLE_MS && t - unsettledSince < (if (busy) BUSY_MAX_MS else SETTLE_MAX_MS)) return
                    if (busy && t - unsettledSince < BUSY_MAX_MS) return
                    val cand = (postOff.toLong() / pixels).toInt().coerceIn(0, n - 1)
                    // The first job of a frame clears the page and the compose job follows after the guest has built it (slow under
                    // translation, no job runs in between): a flat page after a real picture is the start of the next frame, keep the
                    // picture on screen until a job has been absent for FLAT_HOLD_MS (then it is a really blank screen).
                    if (pageFlat[cand] && !shownFlat && t - lastMove < FLAT_HOLD_MS) return
                    unsettledSince = 0L
                    page = cand
                    // a record that names a page with nothing in it: show the page that changed last
                    if (pageHash[page] == 0L && pageHash[lastChanged] != 0L) page = lastChanged
                    shownFlat = pageFlat[page]
                }
            }
        }
        val base = if (two) (page * pixels).toInt() else 0
        var hash = page.toLong()
        val last = base + pixels.toInt() - 4
        var i = base
        while (i <= last) { hash = 31 * hash + b.getInt(i); i += 2048 }
        val count = if (!two && b.capacity() >= pixels + 8) b.getInt(pixels.toInt()) else 0
        val rung = rings != ringSeen || count != countSeen
        countSeen = count
        ringSeen = rings
        quiet++
        val force = quiet > 30 && quiet % 64 == 0      // idle: a full look about once a second, whatever the checks say
        if (rung || hash != lastHash || force) {
            if (format != 2) {
                // RGB565 and RGBA/RGBX: the bitmap's own memory layout, one copy. RGBX's alpha byte is padding, so the
                // bitmap is marked opaque instead of rewriting every pixel (a 1080×1920 frame cost the loop most of a core)
                b.limit(base + pixels.toInt()); b.position(base)
                bitmap.copyPixelsFromBuffer(b)
                b.clear()
                if (format == 1 && bitmap.hasAlpha()) bitmap.setHasAlpha(false)
            } else {
                // BGRA (TWRP): read as ARGB ints; the alpha byte is padding (TWRP leaves 0), so force it opaque
                val n = w * h
                val px = argb?.takeIf { it.size == n } ?: IntArray(n).also { argb = it }
                val ib = b.duplicate().order(java.nio.ByteOrder.LITTLE_ENDIAN).position(base).let { (it as java.nio.ByteBuffer).asIntBuffer() }
                ib.get(px, 0, n)
                for (k in 0 until n) px[k] = px[k] or -0x1000000
                bitmap.setPixels(px, 0, w, 0, 0, w, h)
            }
            if (hash != lastHash || rung) {
                quiet = 0
                lastHash = hash
                changed++
                trace(bitmap)
                shown++
                val now = SystemClock.elapsedRealtime()
                if (changedAt == 0L) changedAt = now
                if (now - changedAt > 1000) { fps = changed * 1000f / (now - changedAt); changed = 0; changedAt = now; android.util.Log.d("aemu-screen", "fb0 %.1f fps".format(fps)) }
            }
            postInvalidateOnAnimation()
        }
    }

    private fun recoveryPage(pageCount: Int): Int? {
        val file = framebufferPage ?: return null
        val record = framebufferPageBuffer ?: runCatching {
            RandomAccessFile(file, "r").use {
                if (it.length() >= Int.SIZE_BYTES) {
                    it.channel.map(FileChannel.MapMode.READ_ONLY, 0, Int.SIZE_BYTES.toLong()).order(ByteOrder.LITTLE_ENDIAN)
                } else null
            }
        }.getOrNull()?.also { framebufferPageBuffer = it } ?: return null
        return record.getInt(0).takeIf { it in 0 until pageCount }
    }

    /** A look at the second half of the 16-bit area (4 times a second at most); see [logoAuto]. The 16 bytes after the first page hold the composer's frame counter. */
    private fun detectLogoFormat(f: File) {
        val now = System.currentTimeMillis()
        if (now - logoCheckAt < 250) return
        logoCheckAt = now
        val page16 = w.toLong() * h * 2
        val from = page16 + 16
        val to = page16 * 2
        if (f.length() < to) return
        val sum = runCatching {
            RandomAccessFile(f, "r").use { r ->
                r.seek(from)
                val chunk = ByteArray(65536)
                var left = (to - from).toInt()
                var hh = 7L
                while (left > 0) {
                    val n = r.read(chunk, 0, minOf(left, chunk.size))
                    if (n <= 0) break
                    for (i in 0 until n) hh = 31 * hh + chunk[i]
                    left -= n
                }
                hh
            }
        }.getOrNull() ?: return
        if (logoBase == -1L) { logoBase = sum; return }
        if (sum != logoBase) {
            if (!autoPages) pages = 2
            format = 2
            android.util.Log.d("aemu-screen", "boot logo writes past the first 16-bit page: showing fb0 as BGRA_8888")
        }
    }

    private fun runDir(): File? = fb?.parentFile?.parentFile?.parentFile?.parentFile?.let { File(it, "run") }

    /** What was shown, for the diag: a line per shown frame (the first 600) and a PNG of every frame whose brightness jumps (the first 8). */
    private fun trace(bm: Bitmap) {
        if (!autoPages || traceLines >= 600 && flashes >= 8) return
        var sum = 0L; var n = 0
        val stepX = maxOf(1, bm.width / 16); val stepY = maxOf(1, bm.height / 24)
        var y = stepY / 2
        while (y < bm.height) { var x = stepX / 2; while (x < bm.width) { val c = bm.getPixel(x, y); sum += ((c shr 16 and 255) + (c shr 8 and 255) + (c and 255)) / 3; n++; x += stepX }; y += stepY }
        val avg = if (n > 0) (sum / n).toInt() else 0
        val jump = prevAvg >= 0 && Math.abs(avg - prevAvg) > 40
        if (traceLines < 600) {
            traceBuf.append(System.currentTimeMillis() % 100000).append(" mode=").append(fbMode).append(" page=").append(page)
                .append(" seq=").append(traceSeq).append(" busy=").append(traceBusy).append(" avg=").append(avg).append(if (jump) " JUMP" else "").append('\n')
            traceLines++
            if (traceLines % 25 == 0 || traceLines == 600) runCatching { File(runDir(), "screen-trace.log").appendText(traceBuf.toString()); traceBuf.setLength(0) }
        }
        if (jump && flashes < 8) {
            flashes++
            runCatching { java.io.FileOutputStream(File(runDir(), "flash-$flashes-page$page-avg$avg.png")).use { bm.compress(Bitmap.CompressFormat.PNG, 90, it) } }
        }
        prevAvg = avg
    }

    /** the shim's record of the last V3D job (see bcmgpu.h): {render target offset, job count}, or null when the shim leaves none */
    private fun postRecord(f: File): Triple<Int, Int, Int>? {
        val ch = raf?.channel ?: return null
        val len = f.length()
        if (len < 16) return null
        postBuf.clear()
        if (ch.read(postBuf, len - 16) != 16) return null
        postBuf.flip()
        if (postBuf.getInt(0) != POST_MAGIC) return null
        return Triple(postBuf.getInt(4), postBuf.getInt(8), postBuf.getInt(12))
    }

    /** the hwcomposer's count of frames written to fb0 (0 when the file has none) */
    private fun fbCount(): Int {
        val b = buf ?: return 0
        val pixels = w * h * (if (format == 0) 2 else 4)
        return if (pages < 2 && b.capacity() >= pixels + 8) b.getInt(pixels) else 0
    }

    override fun onDraw(c: Canvas) {
        dst.set(0, 0, width, height)
        if (passthrough) return
        val b = bmp
        if (b != null) c.drawBitmap(b, null, dst, paint) else c.drawColor(0xff000000.toInt())
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val inp = input ?: return false
        poke()
        if (width <= 0 || height <= 0) return false
        val act = e.actionMasked
        if (roundTouch && act == MotionEvent.ACTION_DOWN) {
            val r = minOf(width, height) / 2f
            val dx = e.x - width / 2f; val dy = e.y - height / 2f
            if (dx * dx + dy * dy > r * r) return false
        }
        if (inp.spenRouting) {
            // S-Pen mode: these touches are the pen's (one contact, with pressure and hover); the guest's touch screen stays quiet
            val liftedIndex = if (act == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
            val over = act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL
            val button = (e.buttonState and MotionEvent.BUTTON_STYLUS_PRIMARY) != 0
            // hi < 0: the event's current position, otherwise the hi-th batched sample (a pen strokes faster than the frame rate)
            fun sample(hi: Int): List<app.aemu.core.SPenProtocol.Contact> {
                val out = ArrayList<app.aemu.core.SPenProtocol.Contact>(e.pointerCount)
                for (i in 0 until e.pointerCount) {
                    if (over || i == liftedIndex) continue
                    val x = if (hi < 0) e.getX(i) else e.getHistoricalX(i, hi)
                    val y = if (hi < 0) e.getY(i) else e.getHistoricalY(i, hi)
                    val pr = if (hi < 0) e.getPressure(i) else e.getHistoricalPressure(i, hi)
                    out.add(app.aemu.core.SPenProtocol.Contact(e.getPointerId(i),
                        app.aemu.core.SPenProtocol.axis(x, width), app.aemu.core.SPenProtocol.axis(y, height),
                        app.aemu.core.SPenProtocol.pressureOf(pr, e.getToolType(i) == MotionEvent.TOOL_TYPE_STYLUS)))
                }
                return out
            }
            if (act == MotionEvent.ACTION_MOVE) for (hi in 0 until e.historySize) inp.penTouch(sample(hi), button)
            inp.penTouch(sample(-1), button)
            return true
        }
        if (inp.mouseEnabled) {
            // mouse: the guest has no touch screen, this view is its touchpad
            val liftedIndex = if (act == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
            val over = act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL
            val contacts = ArrayList<app.aemu.core.TouchpadProtocol.Contact>(e.pointerCount)
            for (i in 0 until e.pointerCount) {
                if (over || i == liftedIndex) continue
                contacts.add(app.aemu.core.TouchpadProtocol.Contact(e.getPointerId(i),
                    app.aemu.core.TouchpadProtocol.pad(gx(e.getX(i)), w), app.aemu.core.TouchpadProtocol.pad(gy(e.getY(i)), h)))
            }
            inp.padTouch(contacts)
            return true
        }
        val up = act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL
        val gone = if (act == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
        // промежуточные точки движения — чтобы жесты и прокрутка были плавными
        val gap = if (inp.rateHz > 0) 1000L / inp.rateHz else 0L
        var prevAt = 0L
        for (hi in 0 until e.historySize) {
            val ht = e.getHistoricalEventTime(hi)
            if (gap > 0 && prevAt != 0L && ht - prevAt < gap) continue
            prevAt = ht
            val pts = ArrayList<InputService.P>(e.pointerCount)
            for (i in 0 until e.pointerCount) {
                if (up || i == gone) continue
                pts.add(InputService.P(e.getPointerId(i), gx(e.getHistoricalX(i, hi)), gy(e.getHistoricalY(i, hi))))
            }
            if (pts.isNotEmpty()) inp.touch(pts, true)
        }
        val pts = ArrayList<InputService.P>(e.pointerCount)
        for (i in 0 until e.pointerCount) {
            if (up || i == gone) continue
            pts.add(InputService.P(e.getPointerId(i), gx(e.getX(i)), gy(e.getY(i))))
        }
        inp.touch(pts, act != MotionEvent.ACTION_MOVE)
        return true
    }

    // A host stylus hovering over the screen: in S-Pen mode the guest's pen comes into range and follows it, and the stylus's
    // own side button reaches the guest as the pen's button (press and release it without touching: Air Command opens).
    override fun onHoverEvent(e: MotionEvent): Boolean = stylusHover(e) || super.onHoverEvent(e)

    // the host reports the side button going down and up as ACTION_BUTTON_PRESS / ACTION_BUTTON_RELEASE, which are not hover events
    override fun onGenericMotionEvent(e: MotionEvent): Boolean = stylusHover(e) || super.onGenericMotionEvent(e)

    private fun stylusHover(e: MotionEvent): Boolean {
        val inp = input ?: return false
        if (!inp.spenRouting || width <= 0 || height <= 0 || e.pointerCount < 1) return false
        if (e.getToolType(0) != MotionEvent.TOOL_TYPE_STYLUS) return false
        when (e.actionMasked) {
            MotionEvent.ACTION_HOVER_ENTER, MotionEvent.ACTION_HOVER_MOVE,
            MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                poke()
                inp.penHover(app.aemu.core.SPenProtocol.axis(e.x, width), app.aemu.core.SPenProtocol.axis(e.y, height),
                    (e.buttonState and MotionEvent.BUTTON_STYLUS_PRIMARY) != 0)
            }
            MotionEvent.ACTION_HOVER_EXIT -> inp.penHoverEnd()
            else -> return false
        }
        return true
    }

    private fun gx(x: Float) = (x * w / width).toInt().coerceIn(0, w - 1)
    private fun gy(y: Float) = (y * h / height).toInt().coerceIn(0, h - 1)
}
