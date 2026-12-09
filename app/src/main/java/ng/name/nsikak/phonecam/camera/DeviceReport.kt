package ng.name.nsikak.phonecam.camera

import android.content.Context
import android.hardware.Camera
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.util.Log

/**
 * Collects the facts that decide M1/M5 design choices (Camera1 vs Camera2, which H.264
 * encoder, which input colour format). Shown on screen and written to logcat (tag PhoneCam).
 */
object DeviceReport {
    private const val TAG = "PhoneCam"
    private const val COLOR_FORMAT_SURFACE = 0x7F000789

    fun build(context: Context): List<String> {
        val out = mutableListOf<String>()
        out += "${Build.MANUFACTURER} ${Build.MODEL} | Android ${Build.VERSION.RELEASE} " +
            "(API ${Build.VERSION.SDK_INT}) | ${Build.SUPPORTED_ABIS.joinToString()}"
        out += camera1Lines()
        out += camera2Lines(context)
        out += encoderLines()
        out.forEach { Log.i(TAG, it) }
        return out
    }

    @Suppress("DEPRECATION")
    private fun camera1Lines(): List<String> = try {
        val n = Camera.getNumberOfCameras()
        val lines = mutableListOf("Camera1: $n camera(s)")
        val info = Camera.CameraInfo()
        for (i in 0 until n) {
            Camera.getCameraInfo(i, info)
            val face = if (info.facing == Camera.CameraInfo.CAMERA_FACING_FRONT) "front" else "back"
            lines += "  id $i: $face, sensor ${info.orientation} deg"
        }
        lines
    } catch (t: Throwable) {
        listOf("Camera1: unavailable (${t.message})")
    }

    private fun camera2Lines(context: Context): List<String> = try {
        val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val lines = mutableListOf("Camera2:")
        for (id in cm.cameraIdList) {
            val c = cm.getCameraCharacteristics(id)
            val face = when (c.get(CameraCharacteristics.LENS_FACING)) {
                CameraCharacteristics.LENS_FACING_FRONT -> "front"
                CameraCharacteristics.LENS_FACING_BACK -> "back"
                else -> "external"
            }
            val level = when (c.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL)) {
                CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY -> "LEGACY"
                CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED -> "LIMITED"
                CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_FULL -> "FULL"
                CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_3 -> "LEVEL_3"
                else -> "other"
            }
            lines += "  id $id: $face, $level"
        }
        lines
    } catch (t: Throwable) {
        listOf("Camera2: unavailable (${t.message})")
    }

    private fun encoderLines(): List<String> = try {
        val lines = mutableListOf("H.264 encoders:")
        val infos = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
        for (info in infos) {
            if (!info.isEncoder || info.supportedTypes.none { it.equals("video/avc", true) }) continue
            val caps = info.getCapabilitiesForType("video/avc")
            val hw = if (Build.VERSION.SDK_INT >= 29) {
                info.isHardwareAccelerated
            } else {
                !info.name.startsWith("OMX.google.") && !info.name.startsWith("c2.android.")
            }
            val vc = caps.videoCapabilities
            val p720 = vc.areSizeAndRateSupported(1280, 720, 30.0)
            val p1080 = vc.areSizeAndRateSupported(1920, 1080, 30.0)
            val f = caps.colorFormats
            val nv12 = MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar in f
            val i420 = MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Planar in f
            val surf = COLOR_FORMAT_SURFACE in f
            lines += "  ${info.name} [${if (hw) "HW" else "SW"}] 720p30=${yn(p720)} 1080p30=${yn(p1080)} " +
                "NV12=${yn(nv12)} I420=${yn(i420)} surface=${yn(surf)}"
        }
        if (lines.size == 1) lines += "  none found"
        lines
    } catch (t: Throwable) {
        listOf("H.264 encoders: query failed (${t.message})")
    }

    private fun yn(b: Boolean) = if (b) "Y" else "N"
}
