# PhoneCam: Android phone as a USB/Wi-Fi webcam for Linux

Status: **plan only, nothing built yet.** Template inspected: `Nsikak1/AndroidVFiveTemplate`.

---

## 1. Goal

Plug in an Android phone, and on Linux a virtual webcam appears that behaves like a native USB camera:

1. Phone is detected automatically, the app is installed/launched automatically, no taps on the phone.
2. Camera frames reach `/dev/videoN` (v4l2loopback) with the lowest latency the hardware allows.
3. Works over USB first, then Wi-Fi.
4. Front/back camera selectable (from phone UI and from the desktop).
5. "Normal" camera mode first (old `android.hardware.Camera`), Camera2 later.

### Success criteria (goals, to be measured, not promised)

| Metric | Goal (USB, 720p30) | Stretch |
|---|---|---|
| Glass-to-glass latency | <= 150 ms | <= 100 ms |
| Time from plug-in to first frame | <= 5 s | <= 3 s |
| Dropped frames over 10 min | < 1 % | near 0 |
| Works in Chrome, Firefox, Zoom/Meet, OBS | yes | yes |

For reference only: scrcpy's README claims 35-70 ms for *screen* mirroring. Camera pipelines add sensor and ISP delay, so do not expect the same number.

---

## 2. Target devices and what they imply

| | Infinix Smart 5 (primary) | Gionee (secondary) |
|---|---|---|
| Android | 10 (API 29) | 7 (API 24) |
| ABI | armv7 (user-stated) | unknown, check with `adb shell getprop ro.product.cpu.abi` |
| Why it matters | Camera2 available; strict background-camera rules | Camera2 may be LEGACY level, so the Camera1 path is essential |

Consequences for the design:

- **Kotlin/Java only on the phone, no native libraries.** This sidesteps ABI problems. If a native lib is ever added, ship `armeabi-v7a`.
- **Both phones are far below Android 12**, so scrcpy's camera mode will not work on either. That is the reason this project exists.
- **Choose Camera1 vs Camera2 at runtime** using `INFO_SUPPORTED_HARDWARE_LEVEL`. LEGACY means use Camera1.
- **Weak CPU:** avoid per-frame CPU work. Camera2 feeds the encoder through its input Surface (zero copy). The Camera1 path needs an NV21 to NV12 conversion each frame; measure it in M1 and move to a GL surface path only if it hurts.
- **Optional encoder hints** (priority, latency, max B-frames) are set by string key name and silently ignored where unsupported. Their API levels vary, so verify on each phone.
- **Android 10 forbids background camera use.** The app must be a visible foreground activity (with a foreground service of type camera) while streaming. Launching with `adb shell am start` from the desktop is the plan; verify on the Infinix that it is not blocked.

---

## 3. Findings this plan rests on

- [S1] scrcpy camera mirroring requires Android 12+.
- [S2] scrcpy mirroring itself needs API 21+; audio needs API 30+.
- [S3] `android.hardware.Camera` is deprecated since API 21; camera2 is the replacement. Both exist on Android 7 and 10.
- [S4] scrcpy tunnels prefer `adb reverse` and fall back to `adb forward`.
- [S5] scrcpy docs point to AutoAdb for "run a command when a device connects".
- [S6] v4l2loopback: Chrome/WebRTC only sees the device when loaded with `exclusive_caps=1`; Secure Boot can block unsigned modules.
- [S7] Android 11+: a foreground service started from the background cannot use the camera; targeting API 34+ requires the `FOREGROUND_SERVICE_CAMERA` permission. The template targets 35.
- [S8] MediaCodec low-latency *decoding* mode is an Android 11 feature (irrelevant here, since the phone encodes and the desktop decodes).
- [S9] ProjectMonitorize (reverse direction, PC to tablet) shows the low-latency recipe: no B-frames, one reference frame, no lookahead, short GOP, USB tunnel for stable latency.

Sources are listed at the end.

---

## 4. Architecture

```
PHONE (Kotlin, minSdk 21)                         LINUX (C++ / Qt 6 + libavcodec)

 CameraSource (interface)                          DeviceWatcher  (adb track-devices)
  |- Camera1Source   (M1)                              |
  |- Camera2Source   (M5)                          Launcher  (install, am start, forward)
      |                                                |
 VideoEncoder (MediaCodec H.264)                   Connection  (USB tunnel | Wi-Fi TCP)
      |                                                |
 FrameSender --- framed packets --->               Decoder  (libavcodec, low delay)
 ControlServer <-- commands -------                    |
      |                                            V4L2Sink  ---> /dev/videoN
 ForegroundService + Activity                      CLI + optional tray/settings window
```

### 4.1 Wire protocol (v1)

One TCP connection (through `adb forward` for USB, direct for Wi-Fi), two directions:

Phone to desktop, per packet: `magic(2) | type(1) | flags(1) | pts_us(8) | length(4) | payload`

- `type`: `CONFIG` (SPS/PPS), `VIDEO`, `INFO` (resolution, rotation, mirror flag, camera id, fps).
- `flags`: keyframe bit.

Desktop to phone: `magic(2) | cmd(1) | len(2) | payload`

- `SWITCH_CAMERA`, `SET_SIZE`, `SET_FPS`, `SET_BITRATE`, `REQUEST_KEYFRAME`, `TORCH`, `STOP`.

USB uses a phone-side `LocalServerSocket` (abstract name) reached by `adb forward tcp:PORT localabstract:phonecam`, so nothing is exposed on the network. Wi-Fi uses a TCP port with a handshake (section 6).

### 4.2 Orientation

Lock the activity to landscape. Send rotation and mirror metadata in `INFO`; the desktop applies rotation/mirroring so the virtual webcam always outputs a fixed landscape size. Front camera is mirrored on the desktop (configurable).

---

## 5. Latency design

Stages: sensor/ISP -> encode -> send -> receive -> decode -> v4l2 write -> app render.

**Phone**
- H.264 Constrained Baseline, no B-frames, CBR, keyframe every 1 s, realtime priority hints where supported.
- Default 1280x720 @ 30 fps, about 4 Mbit/s on USB and 2-2.5 Mbit/s on Wi-Fi.
- Non-blocking sends. If the socket backlog exceeds about 2 frames, drop non-key frames until the next keyframe and request one. Never let a queue build.
- `TCP_NODELAY` on.

**Desktop**
- libavcodec with low-delay flags and **no frame-threading** (frame threads add whole frames of delay); slice threads or one thread are fine at 720p.
- No jitter buffer: always show the newest frame. If decoding falls behind, skip to the next keyframe.
- Write to v4l2loopback in a pixel format Chrome accepts (YUYV or I420), with `max_buffers=2`.

**Measurement (do this from M1, not at the end)**
- Per-stage timestamps (capture, encode out, received, decoded, written), with clock offset estimated over the control channel.
- Glass-to-glass check: point the phone at a millisecond stopwatch on the desktop screen, show the webcam output next to it, photograph both, subtract.

---

## 6. Transports

### USB (M1-M3)
`adb forward` tunnel as above. Requires USB debugging, authorised once.

### Wi-Fi (M4)
1. One-time: `adb tcpip 5555` over USB, then `adb connect IP:5555` (Wireless debugging is Android 11+, so not available on either test phone).
2. Phone listens on a TCP port; discovery through `NsdManager` (mDNS) with the desktop using Avahi.
3. Security: a pairing code shown on the phone and an HMAC handshake, so a stranger on the LAN cannot pull the camera. USB needs none of this.
4. Auto-launch over Wi-Fi works only while adb is connected; otherwise the user opens the app manually.

TCP head-of-line blocking will hurt on bad Wi-Fi. Mitigation is lower bitrate plus the drop-to-keyframe rule. UDP with FEC is out of scope for now.

---

## 7. Auto-detect and auto-launch (M3)

1. `adb track-devices` stream tells the daemon when a device appears, goes `unauthorized`, or disappears.
2. For each new device: check the package is installed (`pm list packages`), compare `versionCode`, install/update the bundled APK if needed.
3. Grant `CAMERA` (`pm grant`) so no dialog appears.
4. Wake the screen (`input keyevent KEYCODE_WAKEUP`) and start the activity: `am start -n <pkg>/.MainActivity --es mode usb`.
5. Set up the forward, connect, send `SWITCH_CAMERA`/size commands, begin decoding.
6. On unplug: close the sink cleanly; the loopback device stays so apps do not crash.

The daemon runs as a systemd **user** service. Keep-screen-on and show-when-locked flags go on the activity so the camera keeps running; behaviour on lock screens differs per Android version and must be checked on both phones.

---

## 8. Repo layout and template changes

```
AndroidVFiveTemplate/            (repo root, template kept)
  app/                           phone app (module :app, minSdk 21 kept)
  desktop/                       C++ / Qt 6 daemon, CMake + ninja
  tools/                         build.sh, install.sh, fake-phone.sh, latency.md
  docs/PLAN.md
```

Template items to change in M0:

- `rootProject.name = "Version 5"` -> `PhoneCam`
- `archivesName = "KidiesQuest"` -> `PhoneCam`
- `namespace` / `applicationId` `ng.name.version5` -> **proposed** `ng.name.nsikak.phonecam`; move package folders, rename `Theme.Version5`
- Manifest permissions: `CAMERA`, `INTERNET`, `FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_CAMERA`, `WAKE_LOCK`; service with `foregroundServiceType="camera"`
- Keep: minSdk 21, compile/target 35, Kotlin 2.0.21, AGP 9.3.1, Compose (settings/preview UI only), the `copyReleaseApk` task (copies to `~/dist`)
- Release is signed with the debug certificate in the template; fine for now, replace before sharing the APK

---

## 9. Milestones and acceptance tests

**M0: Foundation.** Rename, permissions, landscape preview of the back camera on both phones.
Test: preview visible on Infinix and Gionee.

**M1: USB streaming, Camera1.** Camera1 -> NV21 -> NV12 -> MediaCodec -> socket; desktop test client decodes and shows a window.
Test: 10 min stable stream from each phone; per-stage timings logged.

**M2: Virtual webcam.** v4l2loopback sink, `exclusive_caps=1`, stable device name.
Test: visible in Chrome (`webcamtests` style page), Firefox, OBS, a Meet/Zoom call.

**M3: Auto everything.** Device watcher, install, grant, wake, launch, forward, front/back switching from desktop.
Test: plug in a locked/idle phone with the app closed; webcam is live without touching the phone. Unplug/replug 10 times without restarting the daemon.

**M4: Wi-Fi.** Pairing handshake, mDNS discovery, adaptive bitrate, drop-to-keyframe.
Test: 10 min over home Wi-Fi; measure latency vs USB.

**M5: Camera2 mode.** Encoder input Surface, per-device capability query, fallback to Camera1 on LEGACY level, torch/zoom/tap-to-focus.
Test: Infinix runs Camera2 with lower latency than Camera1; Gionee falls back automatically.

**M6: Polish.** Tray/settings (resolution, fps, bitrate, camera), `.deb` package, DKMS/Secure Boot instructions, autostart, README.

---

## 10. Testing without a phone

- `tools/fake-phone.sh` runs an ffmpeg test pattern through an x264 low-latency encode and serves it with the exact wire protocol, so the whole desktop side (decode, v4l2, Chrome) can be developed and unit-tested with no device.
- The Android Gradle build needs Google's Maven/SDK hosts. The sandbox I work in may not be able to reach them, so I would write the app and scripts and you would run `tools/build.sh` locally. The desktop daemon can be compiled and tested in the sandbox.

---

## 11. Risks

| Risk | Plan |
|---|---|
| Android 10 blocks `am start` from adb or the camera from a non-foreground app | Verify on Infinix in M0/M3; fallback is a manual tap on the app icon |
| Infinix encoder adds latency or ignores hints | Measure; tune resolution/bitrate; try the GL-surface path |
| Camera2 LEGACY quirks on Gionee | Camera1 is the default path there |
| v4l2loopback blocked by Secure Boot | Document MOK enrolment; DKMS package |
| Wi-Fi jitter | Lower bitrate, drop-to-keyframe, USB as the recommended mode |
| Desktop on Wayland tray support varies | Core is a CLI/daemon; tray is optional |

---

## 12. Decisions (defaults, change any)

1. Desktop language/toolkit: **C++ with Qt 6 + libavcodec**, matching your existing Qt 6 / CMake / ninja setup. Prototype with the ffmpeg CLI first.
2. App id: `ng.name.nsikak.phonecam`.
3. Audio (phone mic) is **out of scope** for v1; revisit after M4.
4. Default 720p30; 1080p offered if the phone sustains it.
5. USB is the primary supported mode; Wi-Fi is best-effort.

---

## Sources

- [S1] https://github.com/Genymobile/scrcpy/blob/master/doc/camera.md
- [S2] https://github.com/Genymobile/scrcpy (README)
- [S3] https://developer.android.com/reference/android/hardware/Camera
- [S4] https://github.com/Genymobile/scrcpy/blob/master/doc/tunnels.md and https://www.greptile.com/grepository/genymobile/scrcpy/docs/client-server-bootstrap-and-adb-transport
- [S5] scrcpy connection docs (AutoAdb): https://github.com/Genymobile/scrcpy
- [S6] https://github.com/umlaeute/v4l2loopback and https://github.com/umlaeute/v4l2loopback/issues/78
- [S7] https://developer.android.com/develop/background-work/services/fgs/changes and https://developer.android.com/about/versions/11/privacy/foreground-services
- [S8] https://source.android.com/docs/core/media/low-latency-media
- [S9] https://github.com/vinnavannewton/ProjectMonitorize
