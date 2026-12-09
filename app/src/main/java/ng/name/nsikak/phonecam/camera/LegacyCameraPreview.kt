package ng.name.nsikak.phonecam.camera

import android.content.Context
import android.hardware.display.DisplayManager
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.viewinterop.AndroidView

/**
 * Live preview from [LegacyCamera]. The camera is opened when the surface appears and
 * released when it goes away, so pausing/resuming the activity is handled automatically.
 */
@Composable
fun LegacyCameraPreview(
    modifier: Modifier = Modifier,
    onOpened: (LegacyCamera.Opened) -> Unit,
    onError: (String) -> Unit,
) {
    val context = LocalContext.current
    val camera = remember { LegacyCamera() }
    var aspect by remember { mutableFloatStateOf(16f / 9f) }
    var view by remember { mutableStateOf<SurfaceView?>(null) }
    val openedCb by rememberUpdatedState(onOpened)
    val errorCb by rememberUpdatedState(onError)

    // The activity is not recreated on 90 <-> 270 degree flips, so follow the display ourselves.
    DisposableEffect(Unit) {
        val dm = context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
        val listener = object : DisplayManager.DisplayListener {
            override fun onDisplayAdded(displayId: Int) {}
            override fun onDisplayRemoved(displayId: Int) {}
            override fun onDisplayChanged(displayId: Int) {
                view?.display?.rotation?.let { camera.applyDisplayOrientation(it) }
            }
        }
        dm.registerDisplayListener(listener, null)
        onDispose {
            dm.unregisterDisplayListener(listener)
            camera.shutdown()
        }
    }

    AndroidView(
        modifier = modifier.aspectRatio(aspect),
        factory = { ctx ->
            SurfaceView(ctx).also { sv ->
                view = sv
                sv.holder.addCallback(object : SurfaceHolder.Callback {
                    override fun surfaceCreated(holder: SurfaceHolder) {
                        try {
                            val rotation = sv.display?.rotation ?: Surface.ROTATION_90
                            val opened = camera.open(holder, rotation)
                            aspect = opened.width.toFloat() / opened.height
                            openedCb(opened)
                        } catch (t: Throwable) {
                            errorCb(t.message ?: t.javaClass.simpleName)
                        }
                    }

                    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

                    override fun surfaceDestroyed(holder: SurfaceHolder) {
                        camera.release()
                    }
                })
            }
        },
    )
}
