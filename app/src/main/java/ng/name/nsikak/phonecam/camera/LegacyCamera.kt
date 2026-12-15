package ng.name.nsikak.phonecam.camera

import android.graphics.ImageFormat
import android.graphics.Rect
import android.hardware.Camera
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.view.SurfaceHolder
import ng.name.nsikak.phonecam.stream.Protocol
import ng.name.nsikak.phonecam.stream.StreamPipeline
import java.util.concurrent.Callable
import java.util.concurrent.ExecutionException
import java.util.concurrent.FutureTask
import java.util.concurrent.TimeUnit
import kotlin.math.abs

/**
 * "Normal mode" camera: the old android.hardware.Camera API (works on API 21+).
 *
 * The camera is opened on its own thread, so Camera1's preview callbacks (which feed the
 * encoder) run there instead of on the UI thread.
 */
@Suppress("DEPRECATION")
class LegacyCamera : CameraSource {

    private val thread = HandlerThread("PhoneCam-camera").also { it.start() }
    private val handler = Handler(thread.looper)

    private var camera: Camera? = null
    private val info = Camera.CameraInfo()
    private var rotation = 0   // degrees clockwise needed to make the raw frame upright

    override fun open(
        holder: SurfaceHolder,
        displayRotation: Int,
        back: Boolean,
        targetW: Int,
        targetH: Int,
        targetFps: Int,
    ): CameraSource.Opened = onCameraThread { openInternal(holder, displayRotation, back, targetW, targetH, targetFps) }

    /** [displayRotation] is Surface.ROTATION_0..3 (0..3). Safe to call while previewing. */
    override fun applyDisplayOrientation(displayRotation: Int) {
        try { onCameraThread { applyInternal(displayRotation) } } catch (t: Throwable) {
            Log.w(TAG, "applyDisplayOrientation failed", t)
        }
    }

    override fun release() {
        try { onCameraThread { releaseInternal() } } catch (_: Throwable) {}
    }

    /** Release the camera and stop the camera thread. The instance cannot be used afterwards. */
    override fun shutdown() {
        release()
        thread.quitSafely()
    }

    override fun setTorch(on: Boolean) = control { p ->
        if (p.supportedFlashModes?.contains(Camera.Parameters.FLASH_MODE_TORCH) == true) {
            p.flashMode = if (on) Camera.Parameters.FLASH_MODE_TORCH else Camera.Parameters.FLASH_MODE_OFF
        }
    }

    override fun setZoom(ratio: Float) = control { p ->
        if (p.isZoomSupported) {
            val want = (ratio * 100).toInt()
            val ratios = p.zoomRatios
            p.zoom = ratios.indices.minByOrNull { abs(ratios[it] - want) } ?: 0
        }
    }

    override fun applyExposure() = control { p -> setExposureParams(p) }

    private fun setExposureParams(p: Camera.Parameters) {
        if (p.minExposureCompensation != 0 || p.maxExposureCompensation != 0) {
            p.exposureCompensation = CameraSettings.evSteps.coerceIn(p.minExposureCompensation, p.maxExposureCompensation)
        }
        if (p.isAutoExposureLockSupported) p.autoExposureLock = CameraSettings.aeLock
        if (p.isAutoWhiteBalanceLockSupported) p.autoWhiteBalanceLock = CameraSettings.awbLock
    }

    override fun focusAt(x: Float, y: Float) = control { p ->
        val (rx, ry) = CameraSource.uprightToSensor(x, y, rotation)
        val cx = (rx * 2000 - 1000).toInt()
        val cy = (ry * 2000 - 1000).toInt()
        val r = Rect(
            (cx - 150).coerceIn(-1000, 850), (cy - 150).coerceIn(-1000, 850),
            (cx + 150).coerceIn(-850, 1000), (cy + 150).coerceIn(-850, 1000),
        )
        if (p.maxNumFocusAreas > 0) p.focusAreas = listOf(Camera.Area(r, 1000))
        if (p.maxNumMeteringAreas > 0) p.meteringAreas = listOf(Camera.Area(r, 1000))
    }

    /** Read-modify-write of the camera parameters on the camera thread. */
    private fun control(change: (Camera.Parameters) -> Unit) {
        try {
            onCameraThread {
                val c = camera ?: return@onCameraThread
                val p = c.parameters
                change(p)
                c.parameters = p
            }
        } catch (t: Throwable) {
            Log.w(TAG, "camera control failed", t)
        }
    }

    // ---- everything below runs on the camera thread --------------------------------------

    private fun openInternal(
        holder: SurfaceHolder, displayRotation: Int, back: Boolean,
        targetW: Int, targetH: Int, targetFps: Int,
    ): CameraSource.Opened {
        releaseInternal()
        val count = Camera.getNumberOfCameras()
        check(count > 0) { "No camera on this device" }
        val id = findId(back, count)
        val cam = Camera.open(id)
        try {
            val p = cam.parameters
            Log.i(TAG, "Camera1 id=$id preview sizes: " +
                p.supportedPreviewSizes.joinToString { "${it.width}x${it.height}" })
            Log.i(TAG, "Camera1 id=$id fps ranges: " +
                p.supportedPreviewFpsRange.joinToString { "${it[0] / 1000}-${it[1] / 1000}" })
            val size = chooseSize(p.supportedPreviewSizes, targetW, targetH)
            p.setPreviewSize(size.width, size.height)
            p.previewFormat = ImageFormat.NV21
            val fpsRange = chooseFpsRange(p.supportedPreviewFpsRange, targetFps)
            p.setPreviewFpsRange(fpsRange[0], fpsRange[1])
            val fps = (fpsRange[1] / 1000).coerceIn(1, 60)
            Log.i(TAG, "Camera1 id=$id chosen fps range: ${fpsRange[0] / 1000}-${fpsRange[1] / 1000}")
            if (p.supportedFocusModes?.contains(Camera.Parameters.FOCUS_MODE_CONTINUOUS_VIDEO) == true) {
                p.focusMode = Camera.Parameters.FOCUS_MODE_CONTINUOUS_VIDEO
            }
            setExposureParams(p)
            cam.parameters = p
            cam.setPreviewDisplay(holder)
            Camera.getCameraInfo(id, info)
            camera = cam
            applyInternal(displayRotation)
            var caps = 0
            if (p.supportedFlashModes?.contains(Camera.Parameters.FLASH_MODE_TORCH) == true) caps = caps or Protocol.CAP_TORCH
            if (p.isZoomSupported) caps = caps or Protocol.CAP_ZOOM
            if (p.maxNumFocusAreas > 0) caps = caps or Protocol.CAP_FOCUS
            if (p.minExposureCompensation != 0 || p.maxExposureCompensation != 0) caps = caps or Protocol.CAP_EXPOSURE

            // Raw NV21 frames for the encoder. A few reusable buffers avoid garbage per frame.
            val bufSize = size.width * size.height * ImageFormat.getBitsPerPixel(ImageFormat.NV21) / 8
            repeat(3) { cam.addCallbackBuffer(ByteArray(bufSize)) }
            cam.setPreviewCallbackWithBuffer { data, c ->
                StreamPipeline.offerFrame(data, SystemClock.elapsedRealtimeNanos())
                c.addCallbackBuffer(data)
            }
            cam.startPreview()

            val isBack = info.facing == Camera.CameraInfo.CAMERA_FACING_BACK
            Log.i(TAG, "Camera1 opened id=$id back=$isBack preview=${size.width}x${size.height} " +
                "sensorOrientation=${info.orientation} rotation=$rotation")
            CameraSettings.source = this
            StreamPipeline.onCameraOpened(
                StreamPipeline.CamInfo(size.width, size.height, fps, rotation, !isBack, 1, caps)
            )
            return CameraSource.Opened(1, isBack, size.width, size.height, fps, info.orientation)
        } catch (t: Throwable) {
            try { cam.release() } catch (_: Throwable) {}
            camera = null
            throw t
        }
    }

    private fun applyInternal(displayRotation: Int) {
        val cam = camera ?: return
        val front = info.facing == Camera.CameraInfo.CAMERA_FACING_FRONT
        val result = CameraSource.streamRotation(info.orientation, front, displayRotation)
        try {
            cam.setDisplayOrientation(result)
        } catch (t: Throwable) {
            Log.w(TAG, "setDisplayOrientation($result) failed", t)
        }
        // The same angle tells the desktop how to turn the raw (unrotated) encoded frames upright.
        if (rotation != result) {
            rotation = result
            StreamPipeline.setRotation(result)
        }
    }

    private fun releaseInternal() {
        val cam = camera ?: return
        camera = null
        if (CameraSettings.source === this) CameraSettings.source = null
        StreamPipeline.onCameraClosed()
        try { cam.setPreviewCallbackWithBuffer(null) } catch (_: Throwable) {}
        try { cam.stopPreview() } catch (_: Throwable) {}
        try { cam.release() } catch (_: Throwable) {}
        Log.i(TAG, "Camera1 released")
    }

    private fun <T> onCameraThread(block: () -> T): T {
        if (Looper.myLooper() == thread.looper) return block()
        val task = FutureTask(Callable { block() })
        check(handler.post(task)) { "camera thread is gone" }
        try {
            return task.get(8, TimeUnit.SECONDS)
        } catch (e: ExecutionException) {
            throw e.cause ?: e
        }
    }

    private fun findId(back: Boolean, count: Int): Int {
        val want = if (back) Camera.CameraInfo.CAMERA_FACING_BACK else Camera.CameraInfo.CAMERA_FACING_FRONT
        val tmp = Camera.CameraInfo()
        for (i in 0 until count) {
            Camera.getCameraInfo(i, tmp)
            if (tmp.facing == want) return i
        }
        return 0 // requested facing not present: fall back to the first camera
    }

    /** Prefer 16:9 sizes, then the one whose pixel count is closest to the target. */
    private fun chooseSize(sizes: List<Camera.Size>, targetW: Int, targetH: Int): Camera.Size {
        val wide = sizes.filter { abs(it.width.toFloat() / it.height - 16f / 9f) < 0.02f }
        val pool = wide.ifEmpty { sizes }
        return pool.minByOrNull { abs(it.width * it.height - targetW * targetH) } ?: sizes.first()
    }

    /**
     * Without an explicit range many phones let auto-exposure drop to ~10 fps in dim light.
     * Pick the range with max >= target and the highest minimum (ideally a fixed 30-30);
     * trade-off: a high minimum gives a darker/noisier image in low light.
     */
    private fun chooseFpsRange(ranges: List<IntArray>, targetFps: Int): IntArray {
        val want = targetFps * 1000
        val ok = ranges.filter { it[1] >= want }
        if (ok.isNotEmpty()) {
            return ok.sortedWith(compareByDescending<IntArray> { it[0] }.thenBy { it[1] }).first()
        }
        return ranges.maxByOrNull { it[1] } ?: intArrayOf(want, want)
    }

    companion object {
        private const val TAG = "PhoneCam"
    }
}
