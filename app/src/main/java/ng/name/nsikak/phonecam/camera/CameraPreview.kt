package ng.name.nsikak.phonecam.camera

import android.content.Context
import android.hardware.display.DisplayManager
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.viewinterop.AndroidView
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/**
 * Live preview. The camera (Camera2 or Camera1, see [CameraHost]) is opened when the surface
 * appears and whenever [CameraSettings] changes (front/back switch, API change), and released when
 * the surface goes away. Tapping the picture focuses there.
 */
@Composable
fun CameraPreview(
    modifier: Modifier = Modifier,
    onOpened: (CameraSource.Opened) -> Unit,
    onError: (String) -> Unit,
) {
    val context = LocalContext.current
    val host = remember { CameraHost(context.applicationContext) }
    var aspect by remember { mutableFloatStateOf(16f / 9f) }
    var view by remember { mutableStateOf<SurfaceView?>(null) }
    var holder by remember { mutableStateOf<SurfaceHolder?>(null) }
    var tick by remember { mutableIntStateOf(0) }
    val openedCb by rememberUpdatedState(onOpened)
    val errorCb by rememberUpdatedState(onError)

    DisposableEffect(Unit) {
        CameraSettings.listener = { tick++ }   // may fire on any thread; snapshot state allows that
        val dm = context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
        val listener = object : DisplayManager.DisplayListener {
            override fun onDisplayAdded(displayId: Int) {}
            override fun onDisplayRemoved(displayId: Int) {}
            override fun onDisplayChanged(displayId: Int) {
                view?.display?.rotation?.let { host.applyDisplayOrientation(it) }
            }
        }
        dm.registerDisplayListener(listener, null)
        onDispose {
            CameraSettings.listener = null
            dm.unregisterDisplayListener(listener)
            host.shutdown()
        }
    }

    // Opens (or reopens) the camera whenever the surface or the settings change.
    LaunchedEffect(holder, tick) {
        val h = holder ?: return@LaunchedEffect
        try {
            val plan = withContext(Dispatchers.IO) { host.plan() }
            if (plan.camera2) h.setFixedSize(plan.width, plan.height)   // must run on the main thread
            val rotation = view?.display?.rotation ?: Surface.ROTATION_90
            val opened = withContext(Dispatchers.IO) { host.open(h, rotation, plan) }
            aspect = opened.width.toFloat() / opened.height
            openedCb(opened)
        } catch (t: Throwable) {
            errorCb(t.message ?: t.javaClass.simpleName)
        }
    }

    AndroidView(
        modifier = modifier
            .aspectRatio(aspect)
            .pointerInput(Unit) {
                detectTapGestures { p ->
                    host.focusAt((p.x / size.width).coerceIn(0f, 1f), (p.y / size.height).coerceIn(0f, 1f))
                }
            },
        factory = { ctx ->
            SurfaceView(ctx).also { sv ->
                view = sv
                sv.holder.addCallback(object : SurfaceHolder.Callback {
                    override fun surfaceCreated(h: SurfaceHolder) { holder = h }
                    override fun surfaceChanged(h: SurfaceHolder, format: Int, width: Int, height: Int) {}
                    override fun surfaceDestroyed(h: SurfaceHolder) {
                        holder = null
                        host.release()   // must finish before the surface disappears
                    }
                })
            }
        },
    )
}
