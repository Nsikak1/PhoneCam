package ng.name.nsikak.phonecam

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import ng.name.nsikak.phonecam.camera.DeviceReport
import kotlinx.coroutines.delay
import ng.name.nsikak.phonecam.camera.CameraPreview
import ng.name.nsikak.phonecam.camera.CameraSettings
import ng.name.nsikak.phonecam.stream.Pairing
import ng.name.nsikak.phonecam.stream.H264Encoder
import ng.name.nsikak.phonecam.stream.StreamPipeline
import ng.name.nsikak.phonecam.ui.theme.PhoneCamTheme

class MainActivity : ComponentActivity() {

    private var cameraGranted by mutableStateOf(false)
    private var audioGranted by mutableStateOf(false)

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) {
        cameraGranted = hasCameraPermission()
        audioGranted = hasAudioPermission()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        applyDebugExtras(intent)
        cameraGranted = hasCameraPermission()
        audioGranted = hasAudioPermission()
        if (!cameraGranted || !audioGranted) askForPermissions()
        setContent {
            PhoneCamTheme {
                PhoneCamApp(
                    cameraGranted = cameraGranted,
                    audioGranted = audioGranted,
                    onRequestPermission = ::askForPermissions,
                    onOpenSettings = ::openAppSettings,
                )
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        applyDebugExtras(intent)
    }

    /**
     * Knobs, applied when the desktop (or you) launches the app:
     *   adb shell am start -n ng.name.nsikak.phonecam/.MainActivity \
     *       --es api camera2 --es camera front --ei bitrate 3000 --ei colorformat 19
     * api (auto|camera1|camera2) and camera (front|back) reopen the camera at once;
     * bitrate and colorformat take effect the next time a desktop connects.
     */
    private fun applyDebugExtras(i: Intent?) {
        if (i == null) return
        i.getStringExtra("api")?.let { CameraSettings.requestApi(it) }
        i.getStringExtra("camera")?.let { CameraSettings.requestFacing(if (it == "front") 1 else 0) }
        if (i.hasExtra("colorformat")) {
            H264Encoder.colorFormatOverride = i.getIntExtra("colorformat", 0).takeIf { it > 0 }
        }
        if (i.hasExtra("bitrate")) {
            StreamPipeline.bitrateKbps = i.getIntExtra("bitrate", 4000).coerceIn(300, 20000)
        }
    }

    override fun onResume() {
        super.onResume()
        cameraGranted = hasCameraPermission() // e.g. user came back from system settings
        audioGranted = hasAudioPermission()
    }

    private fun hasCameraPermission() =
        ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) ==
            PackageManager.PERMISSION_GRANTED

    private fun hasAudioPermission() =
        ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) ==
            PackageManager.PERMISSION_GRANTED

    private fun askForPermissions() {
        val wanted = buildList {
            add(Manifest.permission.CAMERA)
            add(Manifest.permission.RECORD_AUDIO)   // optional: only for the desktop's "PhoneCam Microphone"
            if (Build.VERSION.SDK_INT >= 33) add(Manifest.permission.POST_NOTIFICATIONS)
        }
        permissionLauncher.launch(wanted.toTypedArray())
    }

    private fun openAppSettings() {
        startActivity(
            Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:$packageName"))
        )
    }
}

@Composable
fun PhoneCamApp(
    cameraGranted: Boolean,
    audioGranted: Boolean,
    onRequestPermission: () -> Unit,
    onOpenSettings: () -> Unit,
) {
    val context = LocalContext.current
    var status by remember { mutableStateOf("PhoneCam | starting camera...") }
    var streamLine by remember { mutableStateOf(StreamPipeline.stats()) }
    var wifiLine by remember { mutableStateOf(StreamPipeline.wifiLine()) }
    LaunchedEffect(Unit) {
        while (true) {
            streamLine = StreamPipeline.stats()
            wifiLine = StreamPipeline.wifiLine()
            delay(1000)
        }
    }
    var showReport by remember { mutableStateOf(true) }
    val report = remember { DeviceReport.build(context) }

    // Foreground camera service lives exactly as long as we hold the permission and the screen. It is
    // restarted when the microphone permission changes so that it can declare the microphone type.
    DisposableEffect(cameraGranted, audioGranted) {
        if (cameraGranted) StreamService.start(context)
        onDispose { if (cameraGranted) StreamService.stop(context) }
    }

    // Screen power (set from the desktop): black screen, lowest or zero backlight, tap to wake.
    var power by remember { mutableIntStateOf(PowerMode.mode) }
    DisposableEffect(Unit) {
        PowerMode.listener = { power = PowerMode.mode }   // may fire on any thread; snapshot state allows that
        onDispose { PowerMode.listener = null }
    }
    LaunchedEffect(power) {
        val w = (context as? Activity)?.window ?: return@LaunchedEffect
        val lp = w.attributes
        lp.screenBrightness = when (power) {
            PowerMode.NORMAL -> WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
            PowerMode.DIM -> 0.01f
            else -> 0f
        }
        w.attributes = lp
    }

    Box(Modifier.fillMaxSize().background(Color.Black)) {
        if (cameraGranted) {
            CameraPreview(
                modifier = Modifier.align(Alignment.Center),
                onOpened = {
                    status = "PhoneCam | Camera${it.api} ${if (it.back) "back" else "front"} " +
                        "${it.width}x${it.height} @${it.fps}" +
                        (if (CameraSettings.lastNote.isEmpty()) "" else " | ${CameraSettings.lastNote}")
                },
                onError = { status = "Camera error: $it" },
            )
        } else {
            Column(
                modifier = Modifier.align(Alignment.Center).padding(24.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text("PhoneCam needs the camera permission", color = Color.White)
                Spacer(Modifier.height(12.dp))
                Button(onClick = onRequestPermission) { Text("Grant permission") }
                TextButton(onClick = onOpenSettings) { Text("Open app settings") }
            }
        }

        Column(
            modifier = Modifier
                .align(Alignment.TopStart)
                .windowInsetsPadding(WindowInsets.safeDrawing)
                .padding(8.dp)
                .background(Color(0x99000000))
                .clickable { showReport = !showReport }
                .padding(6.dp),
        ) {
            Text(status, color = Color.White, fontSize = 12.sp)
            Text(streamLine, color = Color(0xFF9BE89B), fontSize = 12.sp)
            Text(wifiLine, color = Color(0xFF9BC8E8), fontSize = 12.sp)
            Row {
                val white = ButtonDefaults.textButtonColors(contentColor = Color.White)
                TextButton(onClick = { CameraSettings.requestFacing(2) }, colors = white) {
                    Text("Switch camera", fontSize = 12.sp)
                }
                TextButton(onClick = { Pairing.openPairing() }, colors = white) {
                    Text("Pair desktop (new code)", fontSize = 12.sp)
                }
            }
            if (showReport) {
                Column(Modifier.heightIn(max = 220.dp).verticalScroll(rememberScrollState())) {
                    report.forEach { Text(it, color = Color(0xFFCCCCCC), fontSize = 10.sp) }
                }
            }
        }

        if (power != PowerMode.NORMAL) {   // streaming continues underneath; tap anywhere to wake
            Box(Modifier.fillMaxSize().background(Color.Black).clickable { PowerMode.set(PowerMode.NORMAL) })
        }
    }
}
