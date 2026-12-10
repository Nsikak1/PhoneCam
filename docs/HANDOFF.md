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
- M6 (tray/settings GUI [DONE above, polish left], .deb, DKMS/Secure Boot notes, autostart, 90/270 rotation + letterboxing on desktop): TODO.

## Devices (user-stated + measured)
- Primary: Infinix Smart 5 (X657C), Android 10, armv7. Camera1: back (sensor 90), front (sensor 270). Camera2: both FULL.
  H.264 encoders: OMX.MTK.VIDEO.ENCODER.AVC [HW] 720p30 and 1080p30 OK, NV12/I420/Surface all supported;
  c2.android.avc.encoder and OMX.google.h264.encoder are software and cannot do 720p30.
  Found: preview ran ~10 fps in dim light (exposure 100 ms); fixed by choosing the highest-min fps range (LegacyCamera.chooseFpsRange). Not yet re-measured.
- Secondary: Gionee, Android 7 (Camera2 level unknown, probably needs the Camera1 path). Not tested yet.
- Desktop: Ubuntu 26.04, Intel i5-8250U, Wayland, Qt 6.10 installed, user builds with clang/ninja/cmake.

## Layout
app/ phone app; desktop/ C++ daemon (protocol v2 in desktop/src/protocol.h = stream/Protocol.kt; auth.h, adb.h watcher,
mdns.h, control.h, sink.h, decoder.h, main.cpp);
phone: stream/{Protocol,Pairing,Nsd,H264Encoder,StreamPipeline}.kt, camera/{CameraSource(+CameraSettings),LegacyCamera,
Camera2Camera,CameraHost,CameraPreview,DeviceReport}.kt, MainActivity.kt, StreamService.kt.
gui/ Qt control panel (src/main.cpp, mainwindow.{h,cpp}); tools/build_gui.sh phonecam-gui.sh test_gui.sh test_launch.sh.
tools/: build.sh install.sh log.sh build_desktop.sh phonecam.sh setup_virtual_cam.sh, tests test_desktop.sh test_m3.sh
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
5. Desktop converter supports rotation 0/180 only and stretches to the output size (front camera aspect).

## User conventions
Give complete files (not diffs) and numbered commands. Keep answers short. Prefer scripts to verify work.
