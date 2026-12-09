#!/usr/bin/env python3
"""Pretend to be the phone: serve the PhoneCam wire protocol on a TCP port, using an ffmpeg
test pattern as the "camera". Lets you test the desktop side with no phone attached.

  tools/fake_phone.py --port 27183 [--rotation 180] [--size 1280x720] [--fps 30]
  desktop/build/phonecamd --host 127.0.0.1 --port 27183 --device /dev/video10
"""
import argparse
import re
import socket
import struct
import subprocess
import sys
import threading
import time

AUD = re.compile(rb"\x00{2,3}\x01\x09")
START = re.compile(rb"\x00\x00\x01")


def packet(ptype, flags, pts_us, payload):
    return struct.pack(">2sBBqI", b"PC", ptype, flags, pts_us, len(payload)) + payload


def info_packet(w, h, fps, rotation, front):
    return packet(1, 0, 0, struct.pack(">HHBBHB", w, h, fps, 1, rotation, 1 if front else 0))


def nal_types(au):
    starts = [m.start() for m in START.finditer(au)]
    out = []
    for i, s in enumerate(starts):
        e = starts[i + 1] if i + 1 < len(starts) else len(au)
        out.append((au[s + 3] & 0x1F, s, e))
    return out


def config_from(au):
    parts = [au[s:e] for t, s, e in nal_types(au) if t in (7, 8)]
    return b"".join(b"\x00" + p if not p.startswith(b"\x00\x00\x00") else p for p in parts)


def drain_control(conn):
    try:
        while True:
            data = conn.recv(256)
            if not data:
                return
            print("fake phone: control bytes received:", data.hex())
    except OSError:
        pass


def serve_client(conn, args):
    w, h = args.size
    cmd = ["ffmpeg", "-loglevel", "error", "-re", "-f", "lavfi", "-i",
           f"testsrc=size={w}x{h}:rate={args.fps}", "-c:v", "libx264", "-preset", "ultrafast",
           "-tune", "zerolatency", "-profile:v", "baseline", "-pix_fmt", "yuv420p", "-threads", "1",
           "-g", str(args.fps), "-x264-params", "aud=1:repeat-headers=1:bframes=0", "-f", "h264", "-"]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    threading.Thread(target=drain_control, args=(conn,), daemon=True).start()
    t0 = time.monotonic()
    sent_cfg = False
    buf = bytearray()
    try:
        conn.sendall(info_packet(w, h, args.fps, args.rotation, args.front))
        while True:
            chunk = proc.stdout.read1(65536)
            if not chunk:
                break
            buf += chunk
            starts = [m.start() for m in AUD.finditer(buf)]
            for a, b in zip(starts, starts[1:]):
                au = bytes(buf[a:b])
                pts = int((time.monotonic() - t0) * 1e6)
                if not sent_cfg:
                    cfg = config_from(au)
                    if cfg:
                        conn.sendall(packet(2, 0, 0, cfg))
                        sent_cfg = True
                key = any(t == 5 for t, _, _ in nal_types(au))
                conn.sendall(packet(3, 1 if key else 0, pts, au))
            if starts:
                del buf[: starts[-1]]
    except (BrokenPipeError, ConnectionResetError, OSError):
        pass
    finally:
        proc.kill()
        conn.close()
        print("fake phone: client gone")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=27183)
    ap.add_argument("--size", default="1280x720")
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--rotation", type=int, default=0)
    ap.add_argument("--front", action="store_true")
    args = ap.parse_args()
    args.size = tuple(int(x) for x in args.size.split("x"))
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(1)
    print(f"fake phone listening on 127.0.0.1:{args.port}", flush=True)
    while True:
        conn, _ = srv.accept()
        print("fake phone: client connected", flush=True)
        serve_client(conn, args)


if __name__ == "__main__":
    sys.exit(main())
