#!/usr/bin/env python3
"""A pretend `adb` for tests (no phone needed). tools/fake_adb/adb is the wrapper to put on PATH.

  FAKE_ADB_SCRIPT   file with lines:  plug SERIAL | unplug SERIAL | sleep SECONDS   (used by track-devices)
  FAKE_ADB_STATE    file listing the serials that are currently plugged in
  FAKE_ADB_LOG      every other invocation is appended here
"""
import os
import sys
import time

STATE = os.environ.get("FAKE_ADB_STATE", "/tmp/fake_adb_state")
LOG = os.environ.get("FAKE_ADB_LOG", "/tmp/fake_adb_log")


def plugged():
    try:
        return [l.strip() for l in open(STATE) if l.strip()]
    except OSError:
        return []


def write_state(serials):
    open(STATE, "w").write("\n".join(serials) + ("\n" if serials else ""))


def track():
    cur = []
    write_state(cur)

    def emit():
        body = "".join(f"{s}\tdevice\n" for s in cur).encode()
        sys.stdout.buffer.write(b"%04x" % len(body) + body)
        sys.stdout.buffer.flush()

    emit()
    for line in open(os.environ["FAKE_ADB_SCRIPT"]):
        w = line.split()
        if not w:
            continue
        if w[0] == "sleep":
            time.sleep(float(w[1]))
        elif w[0] == "plug" and w[1] not in cur:
            cur.append(w[1]); write_state(cur); emit()
        elif w[0] == "unplug" and w[1] in cur:
            cur.remove(w[1]); write_state(cur); emit()
    time.sleep(3600)


def main():
    args = sys.argv[1:]
    serial = ""
    if len(args) >= 2 and args[0] == "-s":
        serial, args = args[1], args[2:]
    if args[:1] == ["track-devices"]:
        return track()
    with open(LOG, "a") as f:
        f.write(f"{serial} {' '.join(args)}\n")
    ok = serial in plugged() or (not serial and plugged())
    if args[:1] == ["get-state"]:
        print("device" if ok else "error: device not found")
        return 0 if ok else 1
    if not ok:
        print("error: device not found")
        return 1
    if args[:3] == ["shell", "pm", "path"]:
        print("package:/data/app/ng.name.nsikak.phonecam/base.apk")
    elif args[:3] == ["shell", "am", "start"]:
        print("Starting: Intent { cmp=ng.name.nsikak.phonecam/.MainActivity }")
    return 0


if __name__ == "__main__":
    sys.exit(main())
