package ng.name.nsikak.phonecam.camera

import android.view.Surface
import android.view.SurfaceHolder

/** A phone camera that feeds the stream: Camera1 ([LegacyCamera]) or Camera2 ([Camera2Camera]). */
interface CameraSource {

    data class Opened(
        val api: Int,          // 1 = Camera1, 2 = Camera2
        val back: Boolean,
        val width: Int,
        val height: Int,
        val fps: Int,
        val sensorOrientation: Int,
    )

    /** [displayRotation] is Surface.ROTATION_0..3 (0..3). Blocks until the camera is streaming. */
    fun open(
        holder: SurfaceHolder, displayRotation: Int, back: Boolean = true,
        targetW: Int = 1280, targetH: Int = 720, targetFps: Int = 30,
    ): Opened

    fun applyDisplayOrientation(displayRotation: Int)
    fun setTorch(on: Boolean)
    fun setZoom(ratio: Float)

    /** Re-applies [CameraSettings] exposure compensation and AE/AWB locks to the running camera. */
    fun applyExposure() {}

    /** x, y in 0..1 of the upright picture, from its top-left corner. */
    fun focusAt(x: Float, y: Float)

    /** Camera2 only: the encoder's input surface (null = none). [wait] blocks until applied. */
    fun setEncoderSurface(surface: Surface?, wait: Boolean) {}

    fun release()
    fun shutdown()

    companion object {
        /**
         * Maps a point of the upright picture to the raw sensor picture. [rotation] is how many
         * degrees clockwise the raw frame must be turned to look upright.
         */
        fun uprightToSensor(u: Float, v: Float, rotation: Int): Pair<Float, Float> = when (rotation) {
            90 -> Pair(v, 1f - u)
            180 -> Pair(1f - u, 1f - v)
            270 -> Pair(1f - v, u)
            else -> Pair(u, v)
        }

        /** Degrees clockwise to turn a raw frame upright, for a screen in [displayRotation] (0..3). */
        fun streamRotation(sensorOrientation: Int, front: Boolean, displayRotation: Int): Int {
            val degrees = displayRotation * 90
            return if (front) (360 - (sensorOrientation + degrees) % 360) % 360
            else (sensorOrientation - degrees + 360) % 360
        }
    }
}

/** What the user (or the desktop) wants from the camera right now. Changing it reopens the camera. */
object CameraSettings {
    @Volatile var wantBack = true
    @Volatile var api = "auto"            // auto | camera1 | camera2
    @Volatile var forceLegacy = false     // set after Camera2 failed on this phone
    @Volatile var source: CameraSource? = null
    @Volatile var listener: (() -> Unit)? = null
    @Volatile var lastNote = ""

    // What the desktop asked for; kept across camera reopen (front/back switch, resolution change).
    @Volatile var targetW = 1280
    @Volatile var targetH = 720
    @Volatile var targetFps = 30
    @Volatile var evSteps = 0
    @Volatile var aeLock = false
    @Volatile var awbLock = false

    fun requestResolution(w: Int, h: Int) {
        if (w < 160 || h < 120 || (w == targetW && h == targetH)) return
        targetW = w
        targetH = h
        listener?.invoke()
    }

    fun requestFps(fps: Int) {
        val f = fps.coerceIn(5, 60)
        if (f == targetFps) return
        targetFps = f
        listener?.invoke()
    }

    fun setExposure(ev: Int?, ae: Boolean?, awb: Boolean?) {
        if (ev != null) evSteps = ev
        if (ae != null) aeLock = ae
        if (awb != null) awbLock = awb
        source?.applyExposure()
    }

    /** mode: 0 back, 1 front, 2 toggle. */
    fun requestFacing(mode: Int) {
        val newBack = when (mode) { 0 -> true; 1 -> false; else -> !wantBack }
        if (newBack != wantBack) {
            wantBack = newBack
            listener?.invoke()
        }
    }

    fun requestApi(a: String) {
        if (a in listOf("auto", "camera1", "camera2") && a != api) {
            api = a
            forceLegacy = false
            listener?.invoke()
        }
    }

    fun reportFailure(why: String) {
        lastNote = why
        if (!forceLegacy) {
            forceLegacy = true
            listener?.invoke()
        }
    }
}
