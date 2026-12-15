# v4l2loopback, DKMS and Secure Boot

PhoneCam needs the `v4l2loopback` kernel module (the virtual webcam). Ubuntu ships it as a DKMS package:
it is compiled on your machine for your kernel. With **Secure Boot on**, the kernel only loads modules
signed with a key it trusts, so the DKMS build must be signed with a key you enrol once (a "MOK").

## 1. Do I have Secure Boot?

    mokutil --sb-state          # "SecureBoot enabled" or "disabled"

If it says disabled you can stop here: `sudo modprobe v4l2loopback` will just work.

## 2. Install and enrol the key (Secure Boot enabled)

1. `sudo apt install v4l2loopback-dkms` (installing the phonecam .deb does this for you).
2. If this is the first DKMS module on the machine, the installer asks you to **choose a password**. Remember it.
   (Not asked? `sudo mokutil --import /var/lib/shim-signed/mok/MOK.der` asks the same.)
3. **Reboot.** A blue screen ("Perform MOK management") appears:
   *Enroll MOK* -> *Continue* -> *Yes* -> type the password -> *Reboot*. It is on screen for only a few seconds on
   some machines, so do not miss it; if you did, repeat step 2.
4. After the reboot: `sudo modprobe v4l2loopback` then `ls -l /dev/video10`.

DKMS signs every module it builds with that key, so kernel updates keep working with no further steps.

## 3. Checks and common errors

    dkms status                                  # v4l2loopback ... installed (for your running kernel)
    modinfo v4l2loopback | grep -i -E "sig|filename"
    sudo dmesg | grep -i -E "v4l2loopback|module verification|lockdown"
    mokutil --list-enrolled | grep -i -A2 "Issuer"   # your key must be listed

| Symptom | Cause / fix |
| --- | --- |
| `modprobe: ERROR: could not insert 'v4l2loopback': Key was rejected by service` | The MOK is not enrolled yet. Redo steps 2-3 (a missed blue screen is the usual cause). |
| `Module v4l2loopback not found in directory /lib/modules/...` | DKMS did not build for this kernel. Install headers: `sudo apt install linux-headers-$(uname -r)` then `sudo dkms autoinstall`. |
| Kernel was just updated and the module is gone | Reboot into the new kernel first (DKMS builds on install), then `sudo dkms autoinstall` if it was not built. |
| `/dev/video10` exists but Chrome/Zoom do not list "PhoneCam" | The module was loaded without our options (another app loaded it first). `sudo modprobe -r v4l2loopback && sudo modprobe v4l2loopback` (close apps using the camera first). Options live in `/etc/modprobe.d/phonecam-v4l2loopback.conf`. |
| `modprobe -r` says "in use" | `fuser -v /dev/video10` shows who holds it (Chrome tab, ffplay, OBS...). Close it. |

## 4. Last resort

Turning Secure Boot off in the firmware setup also works, but it weakens the machine's boot protection.
Prefer enrolling the key. Do **not** use `mokutil --disable-validation` unless you understand what it does.
