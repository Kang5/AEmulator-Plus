/* Ported from AEmulator 0.0.0.3 (GPL-3.0; see LICENSE); frame source adapted to this fork's grabFrame. */
package app.aemu.core

import android.graphics.Bitmap
import android.graphics.Rect
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.view.Surface
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue

/**
 * Records the guest's screen into an MP4 file (H.264 video, AAC audio when [audio] is given).
 *
 * Frames come from [frame] as ARGB pixels of the guest's resolution ([srcW]x[srcH]), [FPS] times a second, and are drawn onto the
 * encoder's input surface; the encoder's output goes straight into the file.
 *
 * Sound (Added for AEmulator Plus, 2026-12-02): the PCM the guest's audio HAL writes (16 bit stereo, [AudioOut.rate]) is taken from
 * [AudioOut.audioCaptureHook] and encoded to AAC. Both tracks are stamped on one clock, System.nanoTime() (the same clock the
 * video encoder's surface uses for its frame times) relative to the moment of start(), so they cannot drift apart:
 *  - an audio chunk is stamped by its arrival time minus its own length, never by counting samples alone;
 *  - when the guest plays nothing the HAL's FIFO is silent and no chunks arrive; the gap is filled with zeros so the track
 *    keeps its length, and a chunk that arrives late in a burst is placed after the previous one rather than overlapped.
 * The muxer starts when both encoders have reported their format; samples that come earlier wait in a list.
 */
class ScreenRecorder(
    private val out: File,
    private val srcW: Int,
    private val srcH: Int,
    private val frame: (IntArray) -> Boolean,
    private val log: (String) -> Unit,
    private val audio: AudioOut? = null,
) {
    // H.264 wants even sizes
    private val w = srcW and 1.inv()
    private val h = srcH and 1.inv()
    @Volatile private var live = false
    private var worker: Thread? = null
    private var audioWorker: Thread? = null
    private val pcm = LinkedBlockingQueue<Chunk>(512)
    private class Chunk(val data: ByteArray, val atUs: Long)
    /** shared start of both tracks, microseconds of System.nanoTime() */
    private var t0Us = 0L
    // muxer shared by both threads
    private val lock = Object()
    private var muxer: MediaMuxer? = null
    private var vTrack = -1
    private var aTrack = -1
    private var muxStarted = false
    private var wantAudio = false
    private class Pending(val track: Int, val data: ByteArray, val info: MediaCodec.BufferInfo)
    private val pending = ArrayList<Pending>()

    val running: Boolean get() = live
    val file: File get() = out

    fun start(): Boolean {
        if (live) return true
        return runCatching {
            out.parentFile?.mkdirs()
            val fmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h).apply {
                setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
                setInteger(MediaFormat.KEY_BIT_RATE, (w * h * 6).coerceIn(1_000_000, 12_000_000))
                setInteger(MediaFormat.KEY_FRAME_RATE, FPS)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
            }
            val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            val surface = codec.createInputSurface()
            codec.start()
            val mx = MediaMuxer(out.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
            muxer = mx; vTrack = -1; aTrack = -1; muxStarted = false; pending.clear(); pcm.clear()
            // a local copy: smart casts of the property inside the lambdas below were refused ("only safe calls on AudioOut?")
            val au = audio
            val aenc = if (au != null) runCatching { audioEncoder(au.rate) }.onFailure { log("recording: no audio track: ${it.message}") }.getOrNull() else null
            wantAudio = aenc != null
            t0Us = System.nanoTime() / 1000
            live = true
            if (aenc != null) {
                au!!.audioCaptureHook = { b, off, n -> onPcm(b, off, n) }
                audioWorker = Thread({ runAudio(aenc, au!!.rate) }, "screen-rec-audio").apply { start() }
            }
            worker = Thread({ run(codec, surface) }, "screen-rec").apply { start() }
            log("recording: started, ${w}x$h${if (aenc != null) " + audio ${au!!.rate} Hz" else ""} -> ${out.name}")
        }.onFailure { live = false; log("recording: cannot start: ${it.message}") }.isSuccess
    }

    /** Stops and waits for the file to be finished. */
    fun stop() {
        if (!live) return
        live = false
        audio?.audioCaptureHook = null
        runCatching { audioWorker?.join(5000) }
        runCatching { worker?.join(5000) }
        worker = null; audioWorker = null
    }

    private fun audioEncoder(rate: Int): MediaCodec {
        val fmt = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, rate, 2).apply {
            setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
            setInteger(MediaFormat.KEY_BIT_RATE, 128_000)
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16 * 1024)
        }
        val c = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
        c.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        c.start()
        return c
    }

    /** Called on the audio pump's thread: must never block it, so a full queue drops the chunk. */
    private fun onPcm(b: ByteArray, off: Int, n: Int) {
        if (!live || n <= 0) return
        pcm.offer(Chunk(b.copyOfRange(off, off + n), System.nanoTime() / 1000 - t0Us))
    }

    /** Hands an encoded sample to the muxer, or keeps it until both tracks exist. */
    private fun write(track: Int, buf: ByteBuffer, info: MediaCodec.BufferInfo) {
        synchronized(lock) {
            val mx = muxer ?: return
            if (muxStarted) { mx.writeSampleData(track, buf, info); return }
            val d = ByteArray(info.size).also { buf.position(info.offset); buf.limit(info.offset + info.size); buf.get(it) }
            pending += Pending(track, d, MediaCodec.BufferInfo().also { it.set(0, d.size, info.presentationTimeUs, info.flags) })
        }
    }

    private fun trackReady(isVideo: Boolean, format: MediaFormat) {
        synchronized(lock) {
            val mx = muxer ?: return
            if (isVideo) vTrack = mx.addTrack(format) else aTrack = mx.addTrack(format)
            if (vTrack >= 0 && (!wantAudio || aTrack >= 0) && !muxStarted) {
                mx.start(); muxStarted = true
                for (p in pending) mx.writeSampleData(p.track, ByteBuffer.wrap(p.data), p.info)
                pending.clear()
            }
        }
    }

    private fun runAudio(codec: MediaCodec, rate: Int) {
        val info = MediaCodec.BufferInfo()
        val bytesPerUs = rate * 4 / 1_000_000.0           // 16 bit stereo
        var nextUs = -1L                                    // where the next sample would start on the shared clock
        var started = false
        fun drain(end: Boolean) {
            var idle = 0
            while (true) {
                val i = codec.dequeueOutputBuffer(info, if (end) 10_000 else 0)
                when {
                    i == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> trackReady(false, codec.outputFormat)
                    i >= 0 -> {
                        val buf = codec.getOutputBuffer(i)
                        if (buf != null && info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                            info.presentationTimeUs = maxOf(0L, info.presentationTimeUs)
                            write(aTrack, buf, info)
                        }
                        codec.releaseOutputBuffer(i, false)
                        if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
                    }
                    else -> if (!end || ++idle > 300) return
                }
            }
        }
        fun feed(data: ByteArray, ptsUs: Long, eos: Boolean = false) {
            var off = 0
            while (off < data.size || (eos && data.isEmpty())) {
                val i = codec.dequeueInputBuffer(10_000)
                if (i < 0) { drain(false); continue }
                val ib = codec.getInputBuffer(i)!!
                ib.clear()
                val n = minOf(ib.remaining(), data.size - off)
                ib.put(data, off, n)
                val t = ptsUs + (off / bytesPerUs).toLong()
                codec.queueInputBuffer(i, 0, n, t, if (eos && off + n >= data.size) MediaCodec.BUFFER_FLAG_END_OF_STREAM else 0)
                off += n
                drain(false)
                if (data.isEmpty()) break
            }
        }
        try {
            while (live || pcm.isNotEmpty()) {
                val c = pcm.poll(100, java.util.concurrent.TimeUnit.MILLISECONDS)
                if (c == null) {
                    // quiet guest: keep the track as long as the clock by writing the silence that has passed
                    if (started && live) {
                        val now = System.nanoTime() / 1000 - t0Us
                        val gap = now - nextUs
                        if (gap >= SILENCE_MIN_US) {
                            val n = ((gap * bytesPerUs).toInt() and 3.inv()).coerceAtMost(rate * 4)
                            feed(ByteArray(n), nextUs); nextUs += (n / bytesPerUs).toLong()
                        }
                    }
                    drain(false)
                    continue
                }
                val lenUs = (c.data.size / bytesPerUs).toLong()
                // by arrival time: the chunk ended about when it arrived
                val arrivalStart = maxOf(0L, c.atUs - lenUs)
                if (!started) { nextUs = arrivalStart; started = true }
                val gap = arrivalStart - nextUs
                if (gap >= SILENCE_MIN_US) {
                    // nothing came for a while: fill it, so later sound lands where the picture shows it
                    var left = ((gap * bytesPerUs).toInt() and 3.inv())
                    while (left > 0 && live) {
                        val n = minOf(left, 48_000 * 4); feed(ByteArray(n), nextUs); nextUs += (n / bytesPerUs).toLong(); left -= n
                    }
                }
                // a burst (arrived faster than real time) is queued back to back; the next quiet gap realigns it with the clock
                feed(c.data, nextUs)
                nextUs += lenUs
            }
            feed(ByteArray(0), maxOf(nextUs, 0L), eos = true)
            drain(true)
        } catch (t: Throwable) {
            log("recording: audio: ${t.message ?: t}")
        } finally {
            runCatching { codec.stop() }; runCatching { codec.release() }
        }
    }

    private fun run(codec: MediaCodec, surface: Surface) {
        val px = IntArray(srcW * srcH)
        val bmp = Bitmap.createBitmap(srcW, srcH, Bitmap.Config.ARGB_8888)
        val dst = Rect(0, 0, w, h)
        val info = MediaCodec.BufferInfo()
        var frames = 0
        var firstDrawUs = -1L      // clock time of the first frame drawn, relative to t0
        var firstEncUs = Long.MIN_VALUE
        fun drain(end: Boolean) {
            var idle = 0
            while (true) {
                val i = codec.dequeueOutputBuffer(info, if (end) 10_000 else 0)
                when {
                    i == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> trackReady(true, codec.outputFormat)
                    i >= 0 -> {
                        val buf = codec.getOutputBuffer(i)
                        if (buf != null && vTrack >= 0 && info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                            // whatever clock the encoder stamps with, the first frame is put at the moment it was drawn on the
                            // audio's clock and the rest keep their spacing
                            if (firstEncUs == Long.MIN_VALUE) firstEncUs = info.presentationTimeUs
                            info.presentationTimeUs = maxOf(0L, maxOf(firstDrawUs, 0L) + (info.presentationTimeUs - firstEncUs))
                            write(vTrack, buf, info)
                        }
                        codec.releaseOutputBuffer(i, false)
                        if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
                    }
                    // nothing ready: back to drawing; at the end, wait for the encoder's last buffers (3 s at most)
                    else -> if (!end || ++idle > 300) return
                }
            }
        }
        try {
            val step = 1_000_000_000L / FPS
            var next = System.nanoTime()
            while (live) {
                if (frame(px)) {
                    bmp.setPixels(px, 0, srcW, 0, 0, srcW, srcH)
                    if (firstDrawUs < 0) firstDrawUs = System.nanoTime() / 1000 - t0Us
                    val c = surface.lockHardwareCanvas()
                    try { c.drawBitmap(bmp, null, dst, null) } finally { surface.unlockCanvasAndPost(c) }
                    frames++
                }
                drain(false)
                next += step
                val wait = (next - System.nanoTime()) / 1_000_000
                if (wait > 0) Thread.sleep(wait) else next = System.nanoTime()
            }
            codec.signalEndOfInputStream()
            drain(true)
        } catch (t: Throwable) {
            log("recording: ${t.message ?: t}")
        } finally {
            live = false
            runCatching { codec.stop() }; runCatching { codec.release() }
            // the audio thread is the muxer's other writer: let it finish before the file is closed
            audio?.audioCaptureHook = null
            runCatching { audioWorker?.join(5000) }
            synchronized(lock) {
                runCatching { if (muxStarted) muxer?.stop() }; runCatching { muxer?.release() }
                muxer = null; muxStarted = false; pending.clear()
            }
            runCatching { surface.release() }
            log("recording: finished, $frames frames, ${out.length() / 1024} KB")
        }
    }

    companion object { const val FPS = 30; const val SILENCE_MIN_US = 40_000L }
}
