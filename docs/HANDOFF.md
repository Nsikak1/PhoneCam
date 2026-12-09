# PhoneCam handoff (read this first, then docs/PLAN.md)

Goal: use an Android phone as a low-latency USB/Wi-Fi webcam on Linux (virtual webcam via v4l2loopback).
Built from the user's template github.com/Nsikak1/AndroidVFiveTemplate, renamed to PhoneCam,
app id `ng.name.nsikak.phonecam`, Kotlin + Compose, minSdk 21 (Android 5).

## Status
- M0 DONE and run on the Infinix: rename, permissions, camera foreground service, Camera1 landscape preview, on-screen device report.
- M1 + M2 WRITTEN, desktop side TESTED, phone side NOT YET RUN on a device:
  phone: Camera1 NV21 -> hardware H.264 (MediaCodec) -> abstract socket `phonecam`; desktop `phonecamd` (C++17, FFmpeg) -> /dev/video10.
  Verified here: desktop builds with no warnings; `tools/test_desktop.sh` PASS (fake phone, ~36 fps, 1.8 ms/frame); rotation 180 correct;
  new phone Kotlin (stream/*, LegacyCamera, DeviceReport) compiles against android.jar. Compose/androidx files (MainActivity, StreamService) were NOT compiled.
- M3 (auto-detect/launch daemon with `adb track-devices`, front/back switch from desktop), M4 (Wi-Fi), M5 (Camera2), M6 (packaging, tray, settings): TODO. See PLAN.md section 9.
- Already partly present: phonecamd launches the app via adb and reconnects; control commands REQUEST_KEYFRAME and SET_BITRATE exist, SWITCH_CAMERA does not.

## Devices (user-stated + measured)
- Primary: Infinix Smart 5 (X657C), Android 10, armv7. Camera1: back (sensor 90), front (sensor 270). Camera2: both FULL.
  H.264 encoders: OMX.MTK.VIDEO.ENCODER.AVC [HW] 720p30 and 1080p30 OK, NV12/I420/Surface all supported;
  c2.android.avc.encoder and OMX.google.h264.encoder are software and cannot do 720p30.
  Found: preview ran ~10 fps in dim light (exposure 100 ms); fixed by choosing the highest-min fps range (LegacyCamera.chooseFpsRange). Not yet re-measured.
- Secondary: Gionee, Android 7 (Camera2 level unknown, probably needs the Camera1 path). Not tested yet.
- Desktop: Ubuntu 26.04, Intel i5-8250U, Wayland, Qt 6.10 installed, user builds with clang/ninja/cmake.

## Layout
app/ phone app; desktop/ C++ daemon (headers + main.cpp, protocol in desktop/src/protocol.h = stream/Protocol.kt);
tools/ scripts (build.sh install.sh log.sh check_m0.sh check_m1.sh build_desktop.sh phonecam.sh setup_virtual_cam.sh test_desktop.sh fake_phone.py); docs/.

## Verify without the phone (token savers)
- Desktop: `tools/build_desktop.sh && tools/test_desktop.sh`
- Phone Kotlin without androidx can be compile-checked: get kotlinc 2.0.21 from github.com/JetBrains/kotlin/releases and
  android.jar from raw.githubusercontent.com/Sable/android-platforms/master/android-29/android.jar, then kotlinc -classpath android.jar on
  stream/*.kt camera/LegacyCamera.kt camera/DeviceReport.kt. The Android Gradle build itself cannot run in the assistant sandbox (no Google Maven).
- Phone-side logs: `tools/log.sh`; debug knobs: `am start ... --ei colorformat 19` (I420) / `--ei bitrate 3000`.

## Open risks to check first on the device
1. Colour correctness with the MTK encoder (NV12 vs I420 label quirks).
2. Android 10 allowing `adb shell am start` to open the camera app, screen-off/lock behaviour.
3. Real fps after the fps-range fix; real encoder latency; glass-to-glass test (stopwatch on screen) not done yet.
4. v4l2loopback on Ubuntu 26.04 (DKMS availability, Secure Boot).

## User conventions
Give complete files (not diffs) and numbered commands. Keep answers short. Prefer scripts to verify work.
