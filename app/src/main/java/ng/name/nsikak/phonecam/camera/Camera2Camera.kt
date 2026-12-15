package ng.name.nsikak.phonecam.camera

import android.content.Context
import android.graphics.PointF
import android.graphics.Rect
import android.hardware.camera2.CameraAccessException
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.params.MeteringRectangle
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.util.Range
import android.view.Surface
import android.view.SurfaceHolder
import ng.name.nsikak.phonecam.stream.Protocol
import ng.name.nsikak.phonecam.stream.StreamPipeline
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.abs

/**
 * Camera2 mode: the camera draws into two surfaces, the on-screen preview and (while a desktop is
 * connected) the H.264 encoder's input surface, so frames never touch the CPU.
 * Cameras at the LEGACY hardware level are refused ([plan] returns null) and the caller falls
 * back to Camera1.
 */
@Suppress("DEPRECATION")
class Camera2Camera(private val context: Context) : CameraSource {

    data class Plan(val id: String, val back: Boolean, val width: Int, val height: Int, val fps: Int, val fpsRange: Range<Int>)

    private val thread = HandlerThread("PhoneCam-camera2").also { it.start() }
    private val handler = Handler(thread.looper)
    private val manager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
    private val lock = Any()

    private var device: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var previewSurface: Surface? = null
    private var encoderSurface: Surface? = null
    private var chars: CameraCharacteristics? = null
    private var current: Plan? = null
    private var rotation = 0
    private var sensorOrientation = 0
    private var front = false
    private var torch = false
    private var zoom = 1f
    private var afPoint: PointF? = null   // in raw sensor coordinates, 0..1

    /** Camera id, size and fps range we would use, or null if Camera2 is not suitable here. */
    fun plan(back: Boolean, targetW: Int = 1280, targetH: Int = 720, targetFps: Int = 30): Plan? = try {
        val id = findId(back)
        val ch = if (id != null) manager.getCameraCharacteristics(id) else null
        val level = ch?.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL)
        val sizes = ch?.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            ?.getOutputSizes(SurfaceHolder::class.java)
        if (id == null || ch == null || sizes == null || sizes.isEmpty() ||
            level == CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY) {
            null
        } else {
            val wide = sizes.filter { abs(it.width.toFloat() / it.height - 16f / 9f) < 0.02f }
            val size = (wide.ifEmpty { sizes.toList() })
                .minByOrNull { abs(it.width * it.height - targetW * targetH) }!!
            val ranges = ch.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
                ?.toList().orEmpty()
            val ok = ranges.filter { it.upper >= targetFps }
            val range = if (ok.isNotEmpty()) ok.sortedWith(compareByDescending<Range<Int>> { it.lower }.thenBy { it.upper }).first()
            else ranges.maxByOrNull { it.upper } ?: Range(targetFps, targetFps)
            Plan(id, back, size.width, size.height, range.upper.coerceIn(1, 60), range)
        }
    } catch (t: Throwable) {
        Log.w(TAG, "Camera2 plan failed", t)
        null
    }

    override fun open(
        holder: SurfaceHolder, displayRotation: Int, back: Boolean,
        targetW: Int, targetH: Int, targetFps: Int,
    ): CameraSource.Opened {
        release()
        val p = plan(back, targetW, targetH, targetFps)
            ?: throw UnsupportedOperationException("Camera2 not usable here (LEGACY level or no size)")
        val ch = manager.getCameraCharacteristics(p.id)
        synchronized(lock) {
            chars = ch
            current = p
            previewSurface = holder.surface
            torch = false
            zoom = 1f
            afPoint = null
            sensorOrientation = ch.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
            front = ch.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_FRONT
            rotation = CameraSource.streamRotation(sensorOrientation, front, displayRotation)
        }
        val dev = openDevice(p.id)
        synchronized(lock) { device = dev }
        val latch = CountDownLatch(1)
        val ok = AtomicBoolean(false)
        createSession { ok.set(it); latch.countDown() }
        if (!latch.await(6, TimeUnit.SECONDS) || !ok.get()) {
            release()
            throw IllegalStateException("Camera2 capture session failed")
        }
        var caps = 0
        if (ch.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true) caps = caps or Protocol.CAP_TORCH
        if (maxZoom() > 1.01f) caps = caps or Protocol.CAP_ZOOM
        if ((ch.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0) > 0) caps = caps or Protocol.CAP_FOCUS
        val evRange = ch.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
        if (evRange != null && (evRange.lower != 0 || evRange.upper != 0)) caps = caps or Protocol.CAP_EXPOSURE
        CameraSettings.source = this
        StreamPipeline.surfaceSink = { s, wait -> setEncoderSurface(s, wait) }
        Log.i(TAG, "Camera2 opened id=${p.id} back=$back ${p.width}x${p.height}@${p.fps} range=${p.fpsRange} " +
            "sensorOrientation=$sensorOrientation rotation=$rotation")
        StreamPipeline.onCameraOpened(StreamPipeline.CamInfo(p.width, p.height, p.fps, rotation, front, 2, caps))
        return CameraSource.Opened(2, back, p.width, p.height, p.fps, sensorOrientation)
    }

    override fun applyDisplayOrientation(displayRotation: Int) {
        val r = synchronized(lock) {
            val n = CameraSource.streamRotation(sensorOrientation, front, displayRotation)
            if (n == rotation) return
            rotation = n
            n
        }
        StreamPipeline.setRotation(r)
    }

    override fun setTorch(on: Boolean) { synchronized(lock) { torch = on }; applyRepeating() }

    override fun setZoom(ratio: Float) { synchronized(lock) { zoom = ratio.coerceIn(1f, maxZoom()) }; applyRepeating() }

    override fun applyExposure() { applyRepeating() }

    override fun focusAt(x: Float, y: Float) {
        val (rx, ry) = CameraSource.uprightToSensor(x, y, synchronized(lock) { rotation })
        synchronized(lock) { afPoint = PointF(rx, ry) }
        applyRepeating()
    }

    override fun setEncoderSurface(surface: Surface?, wait: Boolean) {
        synchronized(lock) {
            if (encoderSurface === surface) return
            encoderSurface = surface
            if (device == null) return
        }
        val latch = CountDownLatch(1)
        handler.post { createSession { latch.countDown() } }
        if (wait) latch.await(1500, TimeUnit.MILLISECONDS)
    }

    override fun release() {
        val s: CameraCaptureSession?
        val d: CameraDevice?
        synchronized(lock) {
            s = session; d = device
            session = null; device = null; previewSurface = null; encoderSurface = null
        }
        if (d == null && s == null) return
        StreamPipeline.surfaceSink = null
        if (CameraSettings.source === this) CameraSettings.source = null
        try { s?.close() } catch (_: Throwable) {}
        try { d?.close() } catch (_: Throwable) {}
        StreamPipeline.onCameraClosed()   // stops the encoder (its surface was still valid until now)
        Log.i(TAG, "Camera2 released")
    }

    override fun shutdown() {
        release()
        thread.quitSafely()
    }

    // ---------------------------------------------------------------------------------------

    private fun findId(back: Boolean): String? {
        val want = if (back) CameraCharacteristics.LENS_FACING_BACK else CameraCharacteristics.LENS_FACING_FRONT
        return manager.cameraIdList.firstOrNull {
            manager.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == want
        }
    }

    private fun maxZoom(): Float = chars?.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f

    private fun openDevice(id: String): CameraDevice {
        val latch = CountDownLatch(1)
        val result = AtomicReference<CameraDevice?>(null)
        val error = AtomicReference<String?>(null)
        manager.openCamera(id, object : CameraDevice.StateCallback() {
            override fun onOpened(camera: CameraDevice) { result.set(camera); latch.countDown() }
            override fun onDisconnected(camera: CameraDevice) {
                try { camera.close() } catch (_: Throwable) {}
                if (result.get() == null) { error.set("disconnected"); latch.countDown() }
                else CameraSettings.reportFailure("Camera2 disconnected")
            }
            override fun onError(camera: CameraDevice, e: Int) {
                try { camera.close() } catch (_: Throwable) {}
                if (result.get() == null) { error.set("error $e"); latch.countDown() }
                else CameraSettings.reportFailure("Camera2 error $e")
            }
        }, handler)
        if (!latch.await(6, TimeUnit.SECONDS)) throw IllegalStateException("Camera2 open timed out")
        return result.get() ?: throw IllegalStateException("Camera2 open failed: ${error.get()}")
    }

    /** (Re)creates the capture session for the current surfaces. [done] gets true on success. */
    private fun createSession(done: (Boolean) -> Unit) {
        val dev: CameraDevice
        val targets = ArrayList<Surface>()
        val old: CameraCaptureSession?
        synchronized(lock) {
            dev = device ?: return done(false)
            val preview = previewSurface ?: return done(false)
            targets.add(preview)
            encoderSurface?.let { if (it.isValid) targets.add(it) }
            old = session
            session = null
        }
        try { old?.close() } catch (_: Throwable) {}
        try {
            dev.createCaptureSession(targets, object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) {
                    synchronized(lock) { session = s }
                    applyRepeating()
                    done(true)
                }

                override fun onConfigureFailed(s: CameraCaptureSession) {
                    CameraSettings.reportFailure("Camera2 session configure failed")
                    done(false)
                }
            }, handler)
        } catch (e: Exception) {
            Log.w(TAG, "createCaptureSession failed", e)
            done(false)
        }
    }

    private fun applyRepeating() {
        try {
            synchronized(lock) {
                val dev = device ?: return
                val s = session ?: return
                val ch = chars ?: return
                val p = current ?: return
                val preview = previewSurface ?: return
                val enc = encoderSurface?.takeIf { it.isValid }
                val b = dev.createCaptureRequest(
                    if (enc != null) CameraDevice.TEMPLATE_RECORD else CameraDevice.TEMPLATE_PREVIEW)
                b.addTarget(preview)
                if (enc != null) b.addTarget(enc)
                b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, p.fpsRange)
                val afModes = ch.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES)?.toList().orEmpty()
                if (CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO in afModes) {
                    b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                }
                // Exposure compensation (in the camera's own steps) and AE / white-balance locks:
                // a locked exposure stops the picture pumping in dim rooms or when you move.
                val evRange = ch.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE)
                if (evRange != null) {
                    b.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION,
                        CameraSettings.evSteps.coerceIn(evRange.lower, evRange.upper))
                }
                if (ch.get(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE) == true) {
                    b.set(CaptureRequest.CONTROL_AE_LOCK, CameraSettings.aeLock)
                }
                if (ch.get(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE) == true) {
                    b.set(CaptureRequest.CONTROL_AWB_LOCK, CameraSettings.awbLock)
                }
                if (ch.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true) {
                    b.set(CaptureRequest.FLASH_MODE,
                        if (torch) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF)
                }
                val active = ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
                if (active != null) {
                    if (zoom > 1.01f) {
                        val w = (active.width() / zoom).toInt()
                        val h = (active.height() / zoom).toInt()
                        val l = active.left + (active.width() - w) / 2
                        val t = active.top + (active.height() - h) / 2
                        b.set(CaptureRequest.SCALER_CROP_REGION, Rect(l, t, l + w, t + h))
                    }
                    val pt = afPoint
                    if (pt != null && (ch.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0) > 0) {
                        val bw = active.width() / 10
                        val bh = active.height() / 10
                        val x = (active.left + pt.x * active.width() - bw / 2).toInt()
                            .coerceIn(active.left, active.right - bw)
                        val y = (active.top + pt.y * active.height() - bh / 2).toInt()
                            .coerceIn(active.top, active.bottom - bh)
                        val region = arrayOf(MeteringRectangle(x, y, bw, bh, MeteringRectangle.METERING_WEIGHT_MAX))
                        b.set(CaptureRequest.CONTROL_AF_REGIONS, region)
                        if ((ch.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AE) ?: 0) > 0) {
                            b.set(CaptureRequest.CONTROL_AE_REGIONS, region)
                        }
                    }
                }
                s.setRepeatingRequest(b.build(), null, handler)
            }
        } catch (e: CameraAccessException) {
            Log.w(TAG, "setRepeatingRequest failed", e)
        } catch (e: IllegalStateException) {
            Log.w(TAG, "session already closed", e)
        }
    }

    companion object {
        private const val TAG = "PhoneCam"
    }
}
