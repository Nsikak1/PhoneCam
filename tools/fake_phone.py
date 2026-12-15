#!/usr/bin/env python3
"""Pretend to be the phone: serve the PhoneCam wire protocol (v2) on a TCP port, using an ffmpeg
test pattern as the "camera". Lets you test the whole desktop side with no device.

  tools/fake_phone.py --port 27183 [--rotation 180] [--size 1280x720] [--fps 30]
      --auth --code 123456     require Wi-Fi style login/pairing like the real app
      --mdns PORT              answer mDNS queries sent to 127.0.0.1:PORT (use phonecamd --mdns-dest)
      --stall-after S          stop sending for 700 ms once, S seconds into a stream (tests adaptive bitrate)
      --frames N               close the connection after N frames
  desktop/build/phonecamd --host 127.0.0.1 --port 27183 --device /dev/video10
"""
import argparse
import hashlib
import math
import hmac
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time

AUD = re.compile(rb"\x00{2,3}\x01\x09")
START = re.compile(rb"\x00\x00\x01")
PHONE_ID = bytes.fromhex("0102030405060708")


def packet(ptype, flags, pts_us, payload):
    return struct.pack(">2sBBqI", b"PC", ptype, flags, pts_us, len(payload)) + payload


def info_packet(w, h, fps, rotation, front, api=2, caps=31):
    return packet(1, 0, 0, struct.pack(">HHBBHBBB", w, h, fps, 1, rotation, 1 if front else 0, api, caps))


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


def recv_exact(conn, n):
    buf = b""
    while len(buf) < n:
        chunk = conn.recv(n - len(buf))
        if not chunk:
            raise OSError("closed")
        buf += chunk
    return buf


def read_cmd(conn):
    h = recv_exact(conn, 3)
    n = (h[1] << 8) | h[2]
    return h[0], recv_exact(conn, n) if n else b""


class Client:
    def __init__(self, conn, args, secrets):
        self.conn, self.args, self.secrets = conn, args, secrets
        self.lock = threading.Lock()
        self.front = args.front
        self.rotation = args.rotation
        self.audio_on = False
        self.size = args.size

    def send(self, data):
        with self.lock:
            self.conn.sendall(data)

    def login(self):
        a = self.args
        nonce = os.urandom(16)
        self.send(packet(4, 0, 0, nonce + PHONE_ID + b"\x01"))
        cmd, body = read_cmd(self.conn)
        if cmd not in (10, 11) or len(body) != 48:
            return False
        cid, proof = body[:16], body[16:]
        if cmd == 11:  # pairing
            key = a.code.encode()
            good = hmac.new(key, b"pair" + nonce + cid, hashlib.sha256).digest()
            ok = hmac.compare_digest(good, proof)
            if ok:
                self.secrets[cid] = hmac.new(key, b"secret" + nonce + cid, hashlib.sha256).digest()
                print("fake phone: paired a desktop", flush=True)
        else:
            key = self.secrets.get(cid)
            ok = bool(key) and hmac.compare_digest(
                hmac.new(key, b"auth" + nonce + cid, hashlib.sha256).digest(), proof)
        self.send(packet(5, 0, 0, b"\x01" if ok else b"\x00"))
        print("fake phone: login", "ok" if ok else "REJECTED", flush=True)
        return ok and cmd == 10  # after pairing the desktop disconnects

    def control_loop(self):
        a = self.args
        try:
            while True:
                cmd, body = read_cmd(self.conn)
                if cmd == 3:
                    mode = body[0] if body else 2
                    self.front = (not self.front) if mode == 2 else bool(mode)
                    self.rotation = 180 if self.front else a.rotation
                    print(f"fake phone: switch camera -> {'front' if self.front else 'back'}", flush=True)
                    self.send(info_packet(*self.size, a.fps, self.rotation, self.front))
                elif cmd == 2:
                    print(f"fake phone: set bitrate {struct.unpack('>I', body)[0] // 1000} kbps", flush=True)
                elif cmd == 9:
                    self.audio_on = bool(body and body[0])
                    print(f"fake phone: audio {'on' if self.audio_on else 'off'}", flush=True)
                elif cmd == 7:
                    print(f"fake phone: ev {struct.unpack('>b', body)[0]}", flush=True)
                elif cmd == 8:
                    print(f"fake phone: locks ae={body[0] & 1} awb={(body[0] >> 1) & 1}", flush=True)
                elif cmd == 12:
                    rw, rh = struct.unpack('>HH', body)
                    print(f"fake phone: resolution {rw}x{rh}", flush=True)
                    self.size = (rw, rh)  # a real phone restarts its encoder and sends a new INFO
                    self.send(info_packet(rw, rh, a.fps, self.rotation, self.front))
                elif cmd == 13:
                    print(f"fake phone: power {['normal', 'dim', 'off'][body[0]]}", flush=True)
                elif cmd == 14:
                    print(f"fake phone: fps {body[0]}", flush=True)
                else:
                    print(f"fake phone: control cmd {cmd} body {body.hex()}", flush=True)
        except OSError:
            pass

    def audio_loop(self):
        n, t = 960, 0  # 20 ms of 48 kHz mono, a 440 Hz tone
        t0 = time.monotonic()
        try:
            while True:
                time.sleep(0.02)
                if not self.audio_on:
                    continue
                pcm = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 440 * (t + i) / 48000))) for i in range(n))
                t += n
                self.send(packet(7, 0, int((time.monotonic() - t0) * 1e6), pcm))
        except OSError:
            pass

    def serve(self):
        a = self.args
        w, h = a.size
        if a.auth and not self.login():
            self.conn.close()
            return
        cmd = ["ffmpeg", "-loglevel", "error", "-re", "-f", "lavfi", "-i",
               f"testsrc=size={w}x{h}:rate={a.fps}", "-c:v", "libx264", "-preset", "ultrafast",
               "-tune", "zerolatency", "-profile:v", "baseline", "-pix_fmt", "yuv420p", "-threads", "1",
               "-g", str(a.fps), "-x264-params", "aud=1:repeat-headers=1:bframes=0", "-f", "h264", "-"]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        threading.Thread(target=self.control_loop, daemon=True).start()
        t0 = time.monotonic()
        stalled = False
        sent_cfg = False
        frames = 0
        buf = bytearray()
        try:
            if a.device_id:
                self.send(packet(6, 0, 0, (a.device_id + "\n" + a.model).encode()))
            self.send(info_packet(w, h, a.fps, self.rotation, self.front))
            threading.Thread(target=self.audio_loop, daemon=True).start()
            while True:
                chunk = proc.stdout.read1(65536)
                if not chunk:
                    break
                buf += chunk
                starts = [m.start() for m in AUD.finditer(buf)]
                for x, y in zip(starts, starts[1:]):
                    au = bytes(buf[x:y])
                    pts = int((time.monotonic() - t0) * 1e6)
                    if not sent_cfg:
                        cfg = config_from(au)
                        if cfg:
                            self.send(packet(2, 0, 0, cfg))
                            sent_cfg = True
                    if a.stall_after and not stalled and time.monotonic() - t0 > a.stall_after:
                        stalled = True
                        time.sleep(0.7)  # frames pile up in the pipe, then arrive late
                    key = any(t == 5 for t, _, _ in nal_types(au))
                    self.send(packet(3, 1 if key else 0, pts, au))
                    frames += 1
                    if a.frames and frames >= a.frames:
                        return
                if starts:
                    del buf[: starts[-1]]
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass
        finally:
            proc.kill()
            self.conn.close()
            print("fake phone: client gone", flush=True)
            if self.args.serve_once:
                os._exit(0)


def mdns_responder(port):
    def name(n):
        return b"".join(bytes([len(p)]) + p.encode() for p in n.split(".")) + b"\x00"

    def rr(n, t, rdata):
        return name(n) + struct.pack(">HHIH", t, 1, 120, len(rdata)) + rdata

    inst, svc, host = "FakePhone._phonecam._tcp.local", "_phonecam._tcp.local", "fakephone.local"
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    while True:
        data, addr = s.recvfrom(2048)
        if b"_phonecam" not in data:
            continue
        answer = rr(svc, 12, name(inst))
        extra = rr(inst, 33, struct.pack(">HHH", 0, 0, ARGS_PORT) + name(host)) + rr(host, 1, bytes([127, 0, 0, 1]))
        s.sendto(struct.pack(">HHHHHH", 0, 0x8400, 0, 1, 0, 2) + answer + extra, addr)
        print("fake phone: answered an mDNS query", flush=True)


ARGS_PORT = 0


def main():
    global ARGS_PORT
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=27183)
    ap.add_argument("--size", default="1280x720")
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--rotation", type=int, default=0)
    ap.add_argument("--front", action="store_true")
    ap.add_argument("--auth", action="store_true")
    ap.add_argument("--code", default="123456")
    ap.add_argument("--mdns", type=int, default=0)
    ap.add_argument("--stall-after", type=float, default=0)
    ap.add_argument("--frames", type=int, default=0)
    ap.add_argument("--device-id", default="", help="send a v3 DEVICE packet (selects a per-phone profile)")
    ap.add_argument("--model", default="Fake Phone")
    ap.add_argument("--serve-once", action="store_true", help="exit after the first client (the app was closed)")
    args = ap.parse_args()
    args.size = tuple(int(x) for x in args.size.split("x"))
    ARGS_PORT = args.port
    if args.mdns:
        threading.Thread(target=mdns_responder, args=(args.mdns,), daemon=True).start()
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(4)
    print(f"fake phone listening on 127.0.0.1:{args.port}", flush=True)
    secrets = {}
    while True:
        conn, _ = srv.accept()
        print("fake phone: client connected", flush=True)
        threading.Thread(target=Client(conn, args, secrets).serve, daemon=True).start()


if __name__ == "__main__":
    sys.exit(main())
