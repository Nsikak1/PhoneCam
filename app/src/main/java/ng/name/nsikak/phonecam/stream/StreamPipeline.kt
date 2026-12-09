package ng.name.nsikak.phonecam.stream

import android.net.LocalServerSocket
import android.net.LocalSocket
import android.net.LocalSocketAddress
import android.os.SystemClock
import android.util.Log
import java.io.DataInputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Glue between the camera (preview frames in), the encoder, and the desktop (one client at a
 * time, over an abstract unix socket that `adb forward` exposes on the PC).
 *
 * The encoder only runs while a desktop is connected AND the camera is open.
 */
object StreamPipeline {
    private const val TAG = "PhoneCam"
    private const val MAX_QUEUED_FRAMES = 3

    data class CamInfo(val width: Int, val height: Int, val fps: Int, val rotation: Int, val front: Boolean)

    private val lock = Any()
    private var cam: CamInfo? = null
    @Volatile private var session: Session? = null
    @Volatile private var encoder: H264Encoder? = null
    private var serverSocket: LocalServerSocket? = null
    @Volatile private var stopping = false
    @Volatile private var lastConfig: ByteArray? = null
    @Volatile var bitrateKbps = 4000
    @Volatile private var note = ""

    private var lastStatsMs = 0L
    private var lastOut = 0L
    private var lastBytes = 0L
    private var lastFps = 0f
    private var lastKbps = 0

    // ---- server lifecycle (called by StreamService) -------------------------------------

    fun startServer() {
        synchronized(lock) {
            if (serverSocket != null) return
            stopping = false
            val ss = try {
                LocalServerSocket(Protocol.LOCAL_SOCKET_NAME)
            } catch (e: IOException) {
                Log.e(TAG, "cannot open local socket", e)
                note = "socket error: ${e.message}"
                return
            }
            serverSocket = ss
            Thread({ acceptLoop(ss) }, "PhoneCam-accept").start()
            Log.i(TAG, "listening on localabstract:${Protocol.LOCAL_SOCKET_NAME}")
        }
    }

    fun stopServer() {
        var ss: LocalServerSocket? = null
        var s: Session? = null
        var e: H264Encoder? = null
        synchronized(lock) {
            stopping = true
            ss = serverSocket
            serverSocket = null
            s = session
            session = null
            e = encoder
            encoder = null
        }
        if (ss != null) {
            // closing alone may not wake a blocked accept(): poke it with a dummy connection
            try {
                val wake = LocalSocket()
                wake.connect(LocalSocketAddress(Protocol.LOCAL_SOCKET_NAME))
                wake.close()
            } catch (_: Exception) {}
            try { ss?.close() } catch (_: IOException) {}
        }
        s?.close()
        e?.stop()
    }

    private fun acceptLoop(ss: LocalServerSocket) {
        while (true) {
            val sock = try { ss.accept() } catch (e: IOException) { break }
            if (stopping) {
                try { sock.close() } catch (_: IOException) {}
                break
            }
            onClient(sock)
        }
        Log.i(TAG, "accept loop ended")
    }

    // ---- camera side (called on the camera thread) --------------------------------------

    fun onCameraOpened(info: CamInfo) {
        synchronized(lock) {
            cam = info
            ensureEncoderLocked()
            session?.enqueue(infoPacket(info))
        }
    }

    fun onCameraClosed() {
        var toStop: H264Encoder? = null
        synchronized(lock) {
            cam = null
            toStop = encoder
            encoder = null
        }
        toStop?.stop()
    }

    fun setRotation(degrees: Int) {
        synchronized(lock) {
            val c = cam ?: return
            cam = c.copy(rotation = degrees)
            session?.enqueue(infoPacket(cam!!))
        }
    }

    /** Called for every NV21 preview frame. Cheap no-op when nobody is watching. */
    fun offerFrame(data: ByteArray, tsNanos: Long) {
        encoder?.encodeNv21(data, tsNanos)
    }

    // ---- desktop side --------------------------------------------------------------------

    private fun onClient(sock: LocalSocket) {
        val s = Session(sock)
        var old: Session? = null
        synchronized(lock) {
            old = session
            session = s
            cam?.let { s.enqueue(infoPacket(it)) }
            lastConfig?.let { s.enqueue(Protocol.Packet(Protocol.TYPE_CONFIG, 0, 0, it)) }
            ensureEncoderLocked()
            encoder?.requestKeyFrame()
        }
        old?.close()
        s.start()
        Log.i(TAG, "desktop connected")
    }

    private fun onSessionClosed(s: Session) {
        var toStop: H264Encoder? = null
        synchronized(lock) {
            if (session === s) {
                session = null
                toStop = encoder
                encoder = null
            }
        }
        toStop?.stop()
        Log.i(TAG, "desktop disconnected")
    }

    private fun ensureEncoderLocked() {
        val c = cam ?: return
        if (session == null || encoder != null) return
        val e = H264Encoder(
            c.width, c.height, c.fps, bitrateKbps * 1000,
            onConfig = { d ->
                lastConfig = d
                session?.enqueue(Protocol.Packet(Protocol.TYPE_CONFIG, 0, 0, d))
            },
            onFrame = { d, key, pts ->
                session?.enqueue(
                    Protocol.Packet(Protocol.TYPE_VIDEO, if (key) Protocol.FLAG_KEY else 0, pts, d)
                )
            },
        )
        try {
            e.start()
            encoder = e
            note = ""
        } catch (t: Exception) {
            Log.e(TAG, "encoder failed", t)
            note = "encoder error: ${t.message}"
        }
    }

    private fun infoPacket(c: CamInfo) =
        Protocol.infoPacket(c.width, c.height, c.fps, c.rotation, c.front)

    fun requestKeyFrame() {
        encoder?.requestKeyFrame()
    }

    fun setBitrate(bps: Int) {
        bitrateKbps = bps / 1000
        encoder?.setBitrate(bps)
    }

    /** One-line status for the on-screen overlay; call about once a second. */
    fun stats(): String {
        val s = session
        val e = encoder
        if (serverSocket == null) return "Stream: server off" + (if (note.isEmpty()) "" else " ($note)")
        if (s == null) return "Stream: waiting for desktop" + (if (note.isEmpty()) "" else " ($note)")
        if (e == null) return "Stream: desktop connected, waiting for camera" +
            (if (note.isEmpty()) "" else " ($note)")
        val now = SystemClock.elapsedRealtime()
        if (now - lastStatsMs >= 800) {
            val out = e.framesOut.get()
            val bytes = e.bytesOut.get()
            if (lastStatsMs != 0L && out >= lastOut) {
                val secs = (now - lastStatsMs) / 1000f
                lastFps = (out - lastOut) / secs
                lastKbps = ((bytes - lastBytes) * 8 / secs / 1000f).toInt()
            }
            lastStatsMs = now
            lastOut = out
            lastBytes = bytes
        }
        return "Stream: ${e.name} | %.1f fps | %d kbps | sent %d | dropped %d".format(
            lastFps, lastKbps, s.sentFrames, e.framesDropped.get() + s.droppedFrames
        )
    }

    // ---- one connected desktop -----------------------------------------------------------

    private class Session(private val sock: LocalSocket) {
        private val queue = LinkedBlockingQueue<Protocol.Packet>()
        @Volatile private var open = true
        @Volatile private var needKey = true
        @Volatile var sentFrames = 0L
            private set
        @Volatile var droppedFrames = 0L
            private set

        fun start() {
            Thread({ writeLoop() }, "PhoneCam-writer").start()
            Thread({ readLoop() }, "PhoneCam-reader").start()
        }

        /**
         * Never let a backlog build: if the desktop falls behind, throw away queued video and
         * wait for the next keyframe (which we request), so the picture jumps to "now".
         */
        fun enqueue(p: Protocol.Packet) {
            if (!open) return
            if (p.type == Protocol.TYPE_VIDEO) {
                if (p.isKey) {
                    if (needKey || queue.size >= MAX_QUEUED_FRAMES) dropQueuedVideo()
                    needKey = false
                } else {
                    if (needKey) {
                        droppedFrames++
                        return
                    }
                    if (queue.size >= MAX_QUEUED_FRAMES) {
                        droppedFrames++
                        needKey = true
                        dropQueuedVideo()
                        requestKeyFrame()
                        return
                    }
                }
            }
            queue.offer(p)
        }

        private fun dropQueuedVideo() {
            val it = queue.iterator()
            while (it.hasNext()) {
                if (it.next().type == Protocol.TYPE_VIDEO) {
                    it.remove()
                    droppedFrames++
                }
            }
        }

        private fun writeLoop() {
            try {
                val out = sock.outputStream
                while (open) {
                    val p = queue.poll(200, TimeUnit.MILLISECONDS) ?: continue
                    out.write(p.toBytes())
                    if (p.type == Protocol.TYPE_VIDEO) sentFrames++
                }
            } catch (e: Exception) {
                Log.i(TAG, "writer ended: ${e.message}")
            } finally {
                close()
            }
        }

        private fun readLoop() {
            try {
                val din = DataInputStream(sock.inputStream)
                while (open) {
                    val cmd = din.readUnsignedByte()
                    val len = din.readUnsignedShort()
                    val payload = ByteArray(len)
                    din.readFully(payload)
                    when (cmd) {
                        Protocol.CMD_REQUEST_KEYFRAME -> requestKeyFrame()
                        Protocol.CMD_SET_BITRATE ->
                            if (len >= 4) setBitrate(ByteBuffer.wrap(payload).int)
                    }
                }
            } catch (e: Exception) {
                Log.i(TAG, "reader ended: ${e.message}")
            } finally {
                close()
            }
        }

        fun close() {
            synchronized(this) {
                if (!open) return
                open = false
            }
            try { sock.shutdownInput() } catch (_: Exception) {}
            try { sock.shutdownOutput() } catch (_: Exception) {}
            try { sock.close() } catch (_: Exception) {}
            onSessionClosed(this)
        }
    }
}
