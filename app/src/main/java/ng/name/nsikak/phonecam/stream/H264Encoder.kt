package ng.name.nsikak.phonecam.stream

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Bundle
import android.util.Log
import android.view.Surface
import java.util.concurrent.atomic.AtomicLong

/**
 * Hardware H.264 encoder. Two ways in:
 *  - NV21 buffers from Camera1 ([encodeNv21]); frames are dropped, never queued, when the encoder
 *    is busy: for a live webcam an old frame is worse than a missing one.
 *  - [surfaceInput] = true: Camera2 draws straight into [inputSurface] (no CPU copy, lowest latency).
 */
class H264Encoder(
    private val width: Int,
    private val height: Int,
    private val fps: Int,
    private val bitrateBps: Int,
    private val surfaceInput: Boolean = false,
    private val onConfig: (ByteArray) -> Unit,
    private val onFrame: (data: ByteArray, key: Boolean, ptsUs: Long) -> Unit,
) {
    var name: String = "?"
        private set

    /** Camera2 target; only set (after start) in surface mode. */
    var inputSurface: Surface? = null
        private set

    val framesIn = AtomicLong()
    val framesDropped = AtomicLong()
    val framesOut = AtomicLong()
    val bytesOut = AtomicLong()

    private var codec: MediaCodec? = null
    private var colorFormat = 0
    private var cbrOk = false
    @Volatile private var running = false
    private var outThread: Thread? = null
    private var baseUs = -1L
    private var outBaseUs = -1L

    private val ySize = width * height
    private val frameSize = ySize * 3 / 2
    private val scratch = ByteArray(frameSize)

    fun start() {
        pickCodec()
        var lastError: Exception? = null
        // Attempt 1 uses every low-latency option; attempt 2 only the basics, in case the
        // vendor encoder rejects one of them.
        for (full in booleanArrayOf(true, false)) {
            val c = MediaCodec.createByCodecName(name)
            try {
                c.configure(buildFormat(full), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                if (surfaceInput) inputSurface = c.createInputSurface()
                c.start()
                codec = c
                Log.i(TAG, "encoder $name ${width}x$height@$fps ${bitrateBps / 1000}kbps " +
                    "colorFormat=$colorFormat full=$full input=${c.inputFormat}")
                break
            } catch (e: Exception) {
                Log.w(TAG, "configure(full=$full) failed", e)
                lastError = e
                try { c.release() } catch (_: Exception) {}
            }
        }
        val c = codec ?: throw IllegalStateException("H.264 encoder would not start", lastError)
        running = true
        outThread = Thread({ drainLoop(c) }, "PhoneCam-encoder-out").also { it.start() }
    }

    fun stop() {
        val c = codec
        codec = null
        running = false
        try { outThread?.join(500) } catch (_: InterruptedException) {}
        if (c != null) {
            try { c.stop() } catch (_: Exception) {}
            try { c.release() } catch (_: Exception) {}
        }
        try { inputSurface?.release() } catch (_: Exception) {}
        inputSurface = null
        Log.i(TAG, "encoder stopped")
    }

    fun requestKeyFrame() {
        try {
            val b = Bundle()
            b.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            codec?.setParameters(b)
        } catch (e: Exception) {
            Log.w(TAG, "requestKeyFrame failed", e)
        }
    }

    fun setBitrate(bps: Int) {
        try {
            val b = Bundle()
            b.putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, bps)
            codec?.setParameters(b)
        } catch (e: Exception) {
            Log.w(TAG, "setBitrate failed", e)
        }
    }

    /** Called on the camera thread for every preview frame. */
    fun encodeNv21(nv21: ByteArray, tsNanos: Long) {
        val c = codec ?: return
        if (surfaceInput || nv21.size < frameSize) return
        framesIn.incrementAndGet()
        val idx = try { c.dequeueInputBuffer(0) } catch (e: Exception) { return }
        if (idx < 0) {
            framesDropped.incrementAndGet()
            return
        }
        val buf = c.getInputBuffer(idx) ?: return
        System.arraycopy(nv21, 0, scratch, 0, ySize)
        if (colorFormat == COLOR_NV12) nv21ToNv12(nv21) else nv21ToI420(nv21)
        buf.clear()
        buf.put(scratch, 0, frameSize)
        val us = tsNanos / 1000
        if (baseUs < 0) baseUs = us
        try {
            c.queueInputBuffer(idx, 0, frameSize, us - baseUs, 0)
        } catch (e: Exception) {
            Log.w(TAG, "queueInputBuffer failed", e)
        }
    }

    // Camera1 NV21 = Y plane, then interleaved V,U. NV12 wants interleaved U,V.
    private fun nv21ToNv12(src: ByteArray) {
        var i = ySize
        while (i + 1 < frameSize) {
            scratch[i] = src[i + 1]
            scratch[i + 1] = src[i]
            i += 2
        }
    }

    // I420 = Y plane, then the whole U plane, then the whole V plane.
    private fun nv21ToI420(src: ByteArray) {
        val quarter = ySize / 4
        var j = 0
        while (j < quarter) {
            val v = src[ySize + 2 * j]
            val u = src[ySize + 2 * j + 1]
            scratch[ySize + j] = u
            scratch[ySize + quarter + j] = v
            j++
        }
    }

    private fun drainLoop(c: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        while (running) {
            val idx = try {
                c.dequeueOutputBuffer(info, 10_000)
            } catch (e: Exception) {
                break
            }
            if (idx >= 0) {
                try {
                    val out = c.getOutputBuffer(idx)
                    if (out != null && info.size > 0) {
                        val data = ByteArray(info.size)
                        out.position(info.offset)
                        out.limit(info.offset + info.size)
                        out.get(data)
                        if ((info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            onConfig(data)
                        } else {
                            framesOut.incrementAndGet()
                            bytesOut.addAndGet(data.size.toLong())
                            // Camera2 stamps frames with the sensor clock: rebase to the first frame.
                            if (outBaseUs < 0) outBaseUs = info.presentationTimeUs
                            val pts = if (surfaceInput) info.presentationTimeUs - outBaseUs else info.presentationTimeUs
                            onFrame(data, (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0, pts)
                        }
                    }
                    c.releaseOutputBuffer(idx, false)
                } catch (e: Exception) {
                    Log.w(TAG, "drain error", e)
                    break
                }
            } else if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                Log.i(TAG, "encoder output format: ${c.outputFormat}")
            }
        }
    }

    private fun buildFormat(full: Boolean): MediaFormat {
        val f = MediaFormat.createVideoFormat(MIME, width, height)
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, colorFormat)
        f.setInteger(MediaFormat.KEY_BIT_RATE, bitrateBps)
        f.setInteger(MediaFormat.KEY_FRAME_RATE, fps)
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        if (full) {
            f.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            if (cbrOk) {
                f.setInteger(MediaFormat.KEY_BITRATE_MODE,
                    MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
            }
            f.setInteger("priority", 0)                         // real-time (ignored if unsupported)
            f.setInteger("prepend-sps-pps-to-idr-frames", 1)    // every keyframe is self-contained
            f.setInteger("low-latency", 1)                      // Android 11+ hint, ignored elsewhere
        }
        return f
    }

    /** Prefer a hardware encoder that supports our size/rate; choose NV12, else I420. */
    private fun pickCodec() {
        fun isSoftware(n: String) = n.startsWith("OMX.google.") || n.startsWith("c2.android.")
        val infos = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            .filter { it.isEncoder && it.supportedTypes.any { t -> t.equals(MIME, true) } }
            .sortedBy { isSoftware(it.name) }
        for (info in infos) {
            val caps = try { info.getCapabilitiesForType(MIME) } catch (e: Exception) { continue }
            val sizeOk = try {
                caps.videoCapabilities.areSizeAndRateSupported(width, height, fps.toDouble())
            } catch (e: Exception) { false }
            if (!sizeOk) continue
            val formats = caps.colorFormats
            val forced = colorFormatOverride
            val cf = when {
                surfaceInput -> if (COLOR_SURFACE in formats) COLOR_SURFACE else continue
                forced != null && forced in formats -> forced
                COLOR_NV12 in formats -> COLOR_NV12
                COLOR_I420 in formats -> COLOR_I420
                else -> continue
            }
            name = info.name
            colorFormat = cf
            cbrOk = try {
                caps.encoderCapabilities.isBitrateModeSupported(
                    MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
            } catch (e: Exception) { false }
            return
        }
        throw IllegalStateException("no usable H.264 encoder for ${width}x$height@$fps")
    }

    companion object {
        private const val TAG = "PhoneCam"
        private const val MIME = "video/avc"
        private const val COLOR_NV12 = MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar // 21
        private const val COLOR_I420 = MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Planar      // 19
        private const val COLOR_SURFACE = MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface        // 0x7F000789

        /** Debug: `adb shell am start ... --ei colorformat 19` forces I420 on the next client connect. */
        @Volatile var colorFormatOverride: Int? = null
    }
}
