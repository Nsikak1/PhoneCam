package ng.name.nsikak.phonecam.stream

import android.content.Context
import android.net.LocalServerSocket
import android.net.LocalSocket
import android.net.LocalSocketAddress
import android.os.Build
import android.os.SystemClock
import android.provider.Settings
import android.util.Log
import android.view.Surface
import ng.name.nsikak.phonecam.PowerMode
import ng.name.nsikak.phonecam.camera.CameraSettings
import java.io.DataInputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.nio.ByteBuffer
import java.security.SecureRandom
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Glue between the camera (frames in), the encoder, and the desktop (one client at a time):
 *  - USB: an abstract unix socket that `adb forward` exposes on the PC (trusted, no login);
 *  - Wi-Fi: a TCP server on [Protocol.TCP_PORT], advertised over mDNS, behind a pairing login.
 *
 * The encoder only runs while a desktop is connected AND the camera is open. With Camera2 the
 * encoder owns an input Surface that the camera draws into ([surfaceSink] tells the camera).
 */
object StreamPipeline {
    private const val TAG = "PhoneCam"
    private const val MAX_QUEUED_FRAMES = 3

    data class CamInfo(
        val width: Int, val height: Int, val fps: Int, val rotation: Int, val front: Boolean,
        val api: Int = 1, val caps: Int = 0,
    )

    /** Set by the Camera2 source: receives the encoder's surface (or null) and whether to wait. */
    @Volatile var surfaceSink: ((Surface?, Boolean) -> Unit)? = null

    private class Conn(val input: InputStream, val output: OutputStream, val closer: () -> Unit)

    private val lock = Any()
    private var cam: CamInfo? = null
    @Volatile private var session: Session? = null
    @Volatile private var encoder: H264Encoder? = null
    private var serverSocket: LocalServerSocket? = null
    private var tcpServer: ServerSocket? = null
    private var tcpNote = ""
    @Volatile private var stopping = false
    @Volatile private var lastConfig: ByteArray? = null
    @Volatile var bitrateKbps = 4000
    @Volatile private var note = ""
    private var appContext: Context? = null
    private var deviceId = "unknown"
    private var deviceModel = Build.MODEL ?: "phone"

    private var lastStatsMs = 0L
    private var lastOut = 0L
    private var lastBytes = 0L
    private var lastFps = 0f
    private var lastKbps = 0

    // ---- server lifecycle (called by StreamService) -------------------------------------

    fun startServer(context: Context) {
        Pairing.init(context)
        appContext = context.applicationContext
        deviceId = try {
            Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID) ?: "unknown"
        } catch (_: Exception) { "unknown" }
        deviceModel = listOfNotNull(Build.MANUFACTURER, Build.MODEL).joinToString(" ").ifBlank { "phone" }
        startTcp(context)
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

    private fun startTcp(context: Context) {
        synchronized(lock) {
            if (tcpServer != null) return
            try {
                val t = ServerSocket()
                t.reuseAddress = true
                t.bind(InetSocketAddress(Protocol.TCP_PORT))
                tcpServer = t
                tcpNote = ""
                Thread({ tcpAcceptLoop(t) }, "PhoneCam-tcp-accept").start()
            } catch (e: IOException) {
                Log.w(TAG, "Wi-Fi server unavailable", e)
                tcpNote = "Wi-Fi server error: ${e.message}"
                return
            }
        }
        Nsd.register(context, Protocol.TCP_PORT)
    }

    private fun tcpAcceptLoop(t: ServerSocket) {
        while (true) {
            val sock = try { t.accept() } catch (e: IOException) { break }
            Thread({ greetTcp(sock) }, "PhoneCam-tcp-login").start()
        }
        Log.i(TAG, "tcp accept loop ended")
    }

    /** Wi-Fi login (see Pairing). Only a successfully authenticated socket becomes the client. */
    private fun greetTcp(sock: Socket) {
        var ok = false
        try {
            sock.tcpNoDelay = true
            sock.sendBufferSize = 32 * 1024     // keep the kernel from hiding a big backlog
            sock.soTimeout = 5000
            val out = sock.getOutputStream()
            val din = DataInputStream(sock.getInputStream())
            val nonce = ByteArray(16).also { SecureRandom().nextBytes(it) }
            val hello = ByteArray(25)
            System.arraycopy(nonce, 0, hello, 0, 16)
            System.arraycopy(Pairing.phoneId, 0, hello, 16, 8)
            hello[24] = if (Pairing.currentCode() != null) 1 else 0
            out.write(Protocol.Packet(Protocol.TYPE_AUTH_CHALLENGE, 0, 0, hello).toBytes())
            out.flush()
            val cmd = din.readUnsignedByte()
            val len = din.readUnsignedShort()
            if (len == 48 && (cmd == Protocol.CMD_AUTH || cmd == Protocol.CMD_PAIR)) {
                val body = ByteArray(48)
                din.readFully(body)
                val clientId = body.copyOfRange(0, 16)
                val proof = body.copyOfRange(16, 48)
                val good = if (cmd == Protocol.CMD_PAIR) Pairing.tryPair(nonce, clientId, proof)
                else Pairing.verifyAuth(nonce, clientId, proof)
                out.write(Protocol.Packet(Protocol.TYPE_AUTH_RESULT, 0, 0,
                    byteArrayOf(if (good) 1 else 0)).toBytes())
                out.flush()
                ok = good && cmd == Protocol.CMD_AUTH   // after pairing the desktop reconnects to log in
            }
        } catch (e: Exception) {
            Log.i(TAG, "login ended: ${e.message}")
        }
        if (!ok) {
            try { sock.close() } catch (_: IOException) {}
            return
        }
        try { sock.soTimeout = 0 } catch (_: Exception) {}
        onClient(Conn(sock.getInputStream(), sock.getOutputStream()) {
            try { sock.shutdownInput() } catch (_: Exception) {}
            try { sock.shutdownOutput() } catch (_: Exception) {}
            try { sock.close() } catch (_: Exception) {}
        })
    }

    fun stopServer() {
        Nsd.unregister()
        var ts: ServerSocket? = null
        synchronized(lock) { ts = tcpServer; tcpServer = null }
        try { ts?.close() } catch (_: IOException) {}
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
            onClient(Conn(sock.inputStream, sock.outputStream) {
                try { sock.shutdownInput() } catch (_: Exception) {}
                try { sock.shutdownOutput() } catch (_: Exception) {}
                try { sock.close() } catch (_: Exception) {}
            })
        }
        Log.i(TAG, "accept loop ended")
    }

    // ---- camera side (called on the camera thread) --------------------------------------

    fun onCameraOpened(info: CamInfo) {
        var created: H264Encoder? = null
        synchronized(lock) {
            cam = info
            session?.enqueue(infoPacket(info))
            created = ensureEncoderLocked()
        }
        attachSurface(created)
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

    private fun onClient(conn: Conn) {
        val s = Session(conn)
        var old: Session? = null
        var created: H264Encoder? = null
        synchronized(lock) {
            old = session
            session = s
            s.enqueue(Protocol.devicePacket(deviceId, deviceModel))   // first: lets the desktop pick this phone's profile
            cam?.let { s.enqueue(infoPacket(it)) }
            lastConfig?.let { s.enqueue(Protocol.Packet(Protocol.TYPE_CONFIG, 0, 0, it)) }
            created = ensureEncoderLocked()
            encoder?.requestKeyFrame()
        }
        attachSurface(created)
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
        if (toStop != null) {
            AudioStreamer.stop()
            PowerMode.set(PowerMode.NORMAL)   // nobody is watching: give the screen back
            surfaceSink?.invoke(null, true)   // camera stops drawing into the encoder before it dies
            toStop?.stop()
        }
        Log.i(TAG, "desktop disconnected")
    }

    /** Returns the encoder if one was just created. Call [attachSurface] on it after unlocking. */
    private fun ensureEncoderLocked(): H264Encoder? {
        val c = cam ?: return null
        if (session == null || encoder != null) return null
        val e = H264Encoder(
            c.width, c.height, c.fps, bitrateKbps * 1000, surfaceInput = c.api == 2,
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
            return e
        } catch (t: Exception) {
            Log.e(TAG, "encoder failed", t)
            note = "encoder error: ${t.message}"
            return null
        }
    }

    private fun attachSurface(e: H264Encoder?) {
        val surface = e?.inputSurface ?: return
        surfaceSink?.invoke(surface, false)
    }

    private fun infoPacket(c: CamInfo): Protocol.Packet {
        val audio = appContext?.let { if (AudioStreamer.permitted(it)) Protocol.CAP_AUDIO else 0 } ?: 0
        return Protocol.infoPacket(c.width, c.height, c.fps, c.rotation, c.front, c.api, c.caps or audio)
    }

    /** Microphone PCM from [AudioStreamer]; goes to whichever desktop is connected right now. */
    fun offerAudio(pcm: ByteArray, ptsUs: Long) {
        session?.enqueue(Protocol.Packet(Protocol.TYPE_AUDIO, 0, ptsUs, pcm))
    }

    private fun setAudio(on: Boolean) {
        if (!on) { AudioStreamer.stop(); return }
        appContext?.let { AudioStreamer.start(it) }
    }

    /** One line for the overlay: where the desktop can reach this phone over Wi-Fi. */
    fun wifiLine(): String {
        if (tcpServer == null) return if (tcpNote.isEmpty()) "Wi-Fi: off" else tcpNote
        val ip = Nsd.localIp() ?: return "Wi-Fi: no network"
        val code = Pairing.currentCode()
        val tail = if (code != null) "pairing code $code (${Pairing.secondsLeft()} s)"
        else "paired desktops: ${Pairing.pairedCount()}"
        return "Wi-Fi: $ip:${Protocol.TCP_PORT} | $tail"
    }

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

    private class Session(private val conn: Conn) {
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
            if (p.type == Protocol.TYPE_AUDIO) {   // small, steady, never held back by the video rules; dropped if the link is jammed
                if (queue.size < 60) queue.offer(p)
                return
            }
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
                val out = conn.output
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
                val din = DataInputStream(conn.input)
                while (open) {
                    val cmd = din.readUnsignedByte()
                    val len = din.readUnsignedShort()
                    val payload = ByteArray(len)
                    din.readFully(payload)
                    when (cmd) {
                        Protocol.CMD_REQUEST_KEYFRAME -> requestKeyFrame()
                        Protocol.CMD_SET_BITRATE ->
                            if (len >= 4) setBitrate(ByteBuffer.wrap(payload).int)
                        Protocol.CMD_SWITCH_CAMERA ->
                            CameraSettings.requestFacing(if (len >= 1) payload[0].toInt() else 2)
                        Protocol.CMD_SET_TORCH ->
                            CameraSettings.source?.setTorch(len >= 1 && payload[0].toInt() != 0)
                        Protocol.CMD_SET_ZOOM ->
                            if (len >= 2) CameraSettings.source?.setZoom(
                                (((payload[0].toInt() and 0xFF) shl 8) or (payload[1].toInt() and 0xFF)) / 100f)
                        Protocol.CMD_SET_EV ->
                            if (len >= 1) CameraSettings.setExposure(payload[0].toInt(), null, null)
                        Protocol.CMD_SET_LOCKS ->
                            if (len >= 1) {
                                val bits = payload[0].toInt()
                                CameraSettings.setExposure(null, (bits and 1) != 0, (bits and 2) != 0)
                            }
                        Protocol.CMD_SET_AUDIO -> setAudio(len >= 1 && payload[0].toInt() != 0)
                        Protocol.CMD_SET_RESOLUTION ->
                            if (len >= 4) CameraSettings.requestResolution(
                                ((payload[0].toInt() and 0xFF) shl 8) or (payload[1].toInt() and 0xFF),
                                ((payload[2].toInt() and 0xFF) shl 8) or (payload[3].toInt() and 0xFF))
                        Protocol.CMD_SET_POWER -> if (len >= 1) PowerMode.set(payload[0].toInt())
                        Protocol.CMD_SET_FPS -> if (len >= 1) CameraSettings.requestFps(payload[0].toInt() and 0xFF)
                        Protocol.CMD_TAP_FOCUS ->
                            if (len >= 4) CameraSettings.source?.focusAt(
                                (((payload[0].toInt() and 0xFF) shl 8) or (payload[1].toInt() and 0xFF)) / 65535f,
                                (((payload[2].toInt() and 0xFF) shl 8) or (payload[3].toInt() and 0xFF)) / 65535f)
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
            try { conn.closer() } catch (_: Exception) {}
            onSessionClosed(this)
        }
    }
}
