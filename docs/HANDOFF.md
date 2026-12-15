# PhoneCam handoff (read this first, then docs/PLAN.md)

Goal: use an Android phone as a low-latency USB/Wi-Fi webcam on Linux (virtual webcam via v4l2loopback).
Built from the user's template github.com/Nsikak1/AndroidVFiveTemplate, renamed to PhoneCam,
app id `ng.name.nsikak.phonecam`, Kotlin + Compose, minSdk 21 (Android 5).

## Status
- M0 DONE and run on the Infinix. M1 + M2 RUN on the Infinix: 1280x720, ~29.6 fps, 3.4-4 Mbit/s, dropped 0,
  decode+convert 2-5 ms, picture visible in ffplay and Chrome (webcamtests). Encoder: OMX.MTK.VIDEO.ENCODER.AVC.
- Fixed after that run: `/dev/video10 is not an output-capable device` came from a strict QUERYCAP check in sink.h
  (v4l2loopback exclusive_caps=1 reports "capture only" while ffplay/Chrome/PipeWire hold the device). sink.h now just
  tries S_FMT, retries 5 s, and prints `fuser -v` advice. The "delay above best" stat now uses a 10 s sliding baseline
  (it crept 11 -> 50 ms over a minute with the old all-time minimum; cause unconfirmed, probably clock drift or a one-off
  low value; the glass-to-glass test is the real answer).
- M3 WRITTEN, desktop side TESTED with no phone (tools/test_m3.sh: fake adb, 10 plug/unplug cycles, `ctl camera toggle`):
  `adb track-devices` watcher, auto install (-g) / grant / wake / dismiss-keyguard / `am start -W` with extras (--es api,
  --es camera, --ei bitrate) / forward, session dropped the moment the phone unplugs, `phonecamd ctl ...` control socket
  (camera front|back|toggle, torch, zoom, focus X Y, bitrate, keyframe, status).
- M4 WRITTEN, desktop side TESTED (tools/test_m4.sh): TCP server in the app (port 27183, SO_SNDBUF 32 KB) behind a pairing
  login (6-digit code, 2 min, 5 tries; HMAC-SHA256, no encryption of video, documented in desktop/src/auth.h), mDNS
  `_phonecam._tcp` via NsdManager + a minimal mDNS client in phonecamd, adaptive bitrate (x0.7 on gap>300 ms / delay>80 ms /
  fps<80%, +10% after 10 s stable; Wi-Fi default on), drop-to-keyframe (already in StreamPipeline.Session).
- M5 WRITTEN (phone only, NOT RUN): Camera2 -> encoder input Surface (no CPU copy) + preview Surface, auto fallback to
  Camera1 on LEGACY level or any Camera2 failure, torch/zoom/tap-to-focus (phone tap and `ctl focus`).
  Phone Kotlin without androidx compiles against android.jar; CameraPreview.kt and MainActivity.kt (Compose) were NOT compiled.
- Post-M5 (user request): daemon no longer relaunches the phone app after you close it: `--launch once` (default) starts
  the app once per plug-in; `always` / `never` available; `phonecamd ctl pause|resume|launch|quit|state`. GUI in gui/ (Qt 6
  Widgets+Network, builds with tools/build_gui.sh): start/stop service, pause, launch, camera/torch/zoom/focus/bitrate,
  ALL daemon options in a Settings tab (QSettings), Wi-Fi pairing, diagnostics, live Log tab (filter, save, copy), tray icon,
  login autostart. GUI runs phonecamd as a child process and talks to it over the ctl socket. Tests: tools/test_launch.sh,
  tools/test_gui.sh (offscreen selftest). Real display/tray NOT seen on a desktop yet (offscreen screenshots only).
- GUI had NO preview at all (cause of "preview shows nothing"). Fixed in M6: phonecamd now serves small RGB frames of exactly
  what the virtual webcam outputs on `$XDG_RUNTIME_DIR/phonecamd.sock.preview` (desktop/src/preview.h, only converts while a
  viewer is connected); the GUI Status tab has a PreviewWidget reading it. test_gui.sh checks frames arrive.
- M6 WRITTEN. Desktop+GUI TESTED with no phone (tools/test_m6.sh, desktop/build/convtest, test_gui.sh); phone Kotlin that does
  not use androidx compiles against android.jar; MainActivity/StreamService/CameraPreview (Compose/androidx) NOT compiled.
  * protocol v3 (additive): DEVICE packet (id + model, sent first), AUDIO packet (PCM s16le 48 kHz mono 20 ms),
    commands SET_EV 7, SET_LOCKS 8, SET_AUDIO 9, SET_RESOLUTION 12, SET_POWER 13, SET_FPS 14, caps EXPOSURE 8 / AUDIO 16.
  * desktop Converter: rotation 0/90/180/270 (clockwise, + user rotate), mirror, brightness/contrast LUT on luma, letterbox
    (default) or stretch. Unit test desktop/tests/convtest.cpp.
  * per-phone profiles (desktop/src/profile.h), phone mic -> virtual "PhoneCam Microphone" (audio.h, pactl + pa_simple),
    `--auto` USB<->Wi-Fi failover (main.cpp usb_step/wifi_step), image controls, 1080p via `ctl res` (+ tools/bench_1080.sh),
    low power = PowerMode (black overlay + backlight 0.01/0.0; real screen-off NOT done: camera is owned by the activity).
  * packaging: tools/build_deb.sh, packaging/{phonecam.service,phonecam.desktop,modprobe-phonecam.conf,SECURE-BOOT.md}.
  * How to run: docs/M6.md.
- Old test_m3.sh grep was stale (looked for "ready, connecting"); fixed.
- M6 left: run on hardware (see risks), GUI/service coexistence (GUI should attach to an already running phonecamd),
  true screen-off (move camera ownership into StreamService), icon, release APK signing.

## Devices (user-stated + measured)
- Primary: Infinix Smart 5 (X657C), Android 10, armv7. Camera1: back (sensor 90), front (sensor 270). Camera2: both FULL.
  H.264 encoders: OMX.MTK.VIDEO.ENCODER.AVC [HW] 720p30 and 1080p30 OK, NV12/I420/Surface all supported;
  c2.android.avc.encoder and OMX.google.h264.encoder are software and cannot do 720p30.
  Found: preview ran ~10 fps in dim light (exposure 100 ms); fixed by choosing the highest-min fps range (LegacyCamera.chooseFpsRange). Not yet re-measured.
- Secondary: Gionee, Android 7 (Camera2 level unknown, probably needs the Camera1 path). Not tested yet.
- Desktop: Ubuntu 26.04, Intel i5-8250U, Wayland, Qt 6.10 installed, user builds with clang/ninja/cmake.

## Layout
app/ phone app; desktop/ C++ daemon (protocol v3 in desktop/src/protocol.h; preview.h profile.h audio.h; tests/convtest.cpp = stream/Protocol.kt; auth.h, adb.h watcher,
mdns.h, control.h, sink.h, decoder.h, main.cpp);
phone: stream/{Protocol,Pairing,Nsd,H264Encoder,StreamPipeline,AudioStreamer}.kt, PowerMode.kt, camera/{CameraSource(+CameraSettings),LegacyCamera,
Camera2Camera,CameraHost,CameraPreview,DeviceReport}.kt, MainActivity.kt, StreamService.kt.
gui/ Qt control panel (src/main.cpp, mainwindow.{h,cpp}); tools/build_gui.sh phonecam-gui.sh test_gui.sh test_launch.sh.
tools/: build.sh build_deb.sh bench_1080.sh test_m6.sh install.sh log.sh build_desktop.sh phonecam.sh setup_virtual_cam.sh, tests test_desktop.sh test_m3.sh
test_m4.sh check_m3.sh (all three, no phone), fake_phone.py fake_adb.py, latency_test.sh + latency_clock.html; docs/M3-M5.md.

## Verify without the phone (token savers)
- Desktop: `tools/check_m3.sh` (needs ffmpeg, python3, cmake, libav*-dev)
- Phone Kotlin without androidx can be compile-checked: get kotlinc 2.0.21 from github.com/JetBrains/kotlin/releases and
  android.jar from raw.githubusercontent.com/Sable/android-platforms/master/android-29/android.jar, then kotlinc -classpath android.jar on
  stream/*.kt camera/LegacyCamera.kt camera/DeviceReport.kt. The Android Gradle build itself cannot run in the assistant sandbox (no Google Maven).
- Phone-side logs: `tools/log.sh`; debug knobs: `am start ... --ei colorformat 19` (I420) / `--ei bitrate 3000`.

## Open risks to check first on the device
1. Camera2 untested on hardware: black/sideways picture? (on-phone preview with a SurfaceView may be rotated in Camera2
   mode while the stream is right; fix would be a TextureView). Force Camera1 with `phonecamd --api camera1`.
2. Camera2 vs Camera1 latency (M5 acceptance) and USB vs Wi-Fi: use tools/latency_test.sh, not measured yet.
3. NsdManager registration / mDNS reply format with a real phone and router (client isolation breaks Wi-Fi mode).
4. Android 10 `am start` / keyguard behaviour with a locked phone (M3 acceptance: webcam live without touching the phone).
5. (done in M6) converter now rotates 0/90/180/270 and letterboxes. Direction convention: `rotation` = degrees CLOCKWISE
   needed to make the decoded frame upright (matches CameraSource). If Camera2 shows sideways: `phonecamd ctl rotate 90|270`.
6. M6 on the phone, all NOT RUN: AudioRecord + foreground service type microphone (Android 10 ok; 14 needs the permission
   granted before the service starts, the activity restarts the service on grant), Camera2/Camera1 EV + AE/AWB lock,
   `res 1080` (Camera1 path copies NV21 on the CPU: watch heat), power dim/off brightness override (OEM may ignore 0.0).
7. Failover: only tested with fake adb + fake phone. Real check: unplug USB mid-call, confirm Chrome keeps the camera.
8. The phone accepts a new client and closes the old session (StreamPipeline.onClient): this is what makes failover seamless.

## User conventions
Give complete files (not diffs) and numbered commands. Keep answers short. Prefer scripts to verify work.
