package ng.name.nsikak.phonecam.camera

import android.content.Context
import android.util.Log
import android.view.SurfaceHolder

/**
 * Picks Camera2 or Camera1 and falls back to Camera1 on any Camera2 problem. Used by the preview.
 * [plan] is cheap and thread-safe; [open] blocks (call it off the main thread).
 */
class CameraHost(context: Context) {
    data class Plan(val camera2: Boolean, val width: Int, val height: Int)

    private val legacy = LegacyCamera()
    private val cam2 = Camera2Camera(context.applicationContext)
    @Volatile private var active: CameraSource? = null

    fun plan(): Plan {
        val wantCam2 = CameraSettings.api != "camera1" && !CameraSettings.forceLegacy
        val p = if (wantCam2) cam2.plan(CameraSettings.wantBack, CameraSettings.targetW, CameraSettings.targetH, CameraSettings.targetFps) else null
        return if (p != null) Plan(true, p.width, p.height) else Plan(false, 0, 0)
    }

    fun open(holder: SurfaceHolder, displayRotation: Int, plan: Plan): CameraSource.Opened {
        val back = CameraSettings.wantBack
        if (plan.camera2) legacy.release() else cam2.release()   // never hold both cameras
        if (plan.camera2) {
            try {
                val o = cam2.open(holder, displayRotation, back, CameraSettings.targetW, CameraSettings.targetH, CameraSettings.targetFps)
                active = cam2
                return o
            } catch (t: Throwable) {
                Log.w(TAG, "Camera2 failed, falling back to Camera1", t)
                cam2.release()
                CameraSettings.lastNote = "Camera2 failed: ${t.message}"
                CameraSettings.forceLegacy = true
            }
        }
        val o = legacy.open(holder, displayRotation, back, CameraSettings.targetW, CameraSettings.targetH, CameraSettings.targetFps)
        active = legacy
        return o
    }

    fun applyDisplayOrientation(displayRotation: Int) { active?.applyDisplayOrientation(displayRotation) }

    fun focusAt(x: Float, y: Float) { active?.focusAt(x, y) }

    fun release() {
        active = null
        legacy.release()
        cam2.release()
    }

    fun shutdown() {
        active = null
        legacy.shutdown()
        cam2.shutdown()
    }

    companion object {
        private const val TAG = "PhoneCam"
    }
}
