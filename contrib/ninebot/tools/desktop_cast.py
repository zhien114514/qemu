#!/usr/bin/env python3
"""Send a bounded local H.264 cast to an already-running QEMU Wi-Fi chardev.

This helper never launches QEMU, edits images, writes GUI controls, uses a
physical NIC, or connects anywhere except IPv4 localhost. Navigation is an
implicit firmware side effect of video reception; it is not reported as
accepted because this process cannot observe the guest A7 logs.
"""
import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
PROBE = ROOT / "probe" / "desktop_cast_test"
STA = bytes.fromhex("020000000123")
IP_STA = socket.inet_aton("192.168.1.23")
IP_AP = socket.inet_aton("192.168.1.1")


def checksum(data):
    if len(data) & 1:
        data += b"\0"
    total = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    total = (total & 0xffff) + (total >> 16)
    total = (total & 0xffff) + (total >> 16)
    return (~total) & 0xffff


def access_units(data):
    starts = [m.start() for m in re.finditer(b"\x00\x00\x00\x01\x09", data)]
    if not starts or starts[0] != 0:
        raise ValueError("Expected Annex-B H.264 with AUD at stream start")
    return [data[a:b] for a, b in zip(starts, starts[1:] + [len(data)])]


def rtp_packets(au, frame, seq=0, fps=10, max_payload=1000):
    if not au or len(au) > 0x28000:
        raise ValueError("Access unit empty or exceeds firmware frame buffer")
    parts = [au[i:i + max_payload] for i in range(0, len(au), max_payload)]
    return [struct.pack("!BBHII", 0x80, 96 | (0x80 if i == len(parts)-1 else 0),
                        (seq + i) & 0xffff, round(frame * 1000 / fps) & 0xffffffff,
                        0x514d0001) + part for i, part in enumerate(parts)]


def ipv4_udp(payload, ident, proto=17, dest_port=None):
    if proto == 17:
        udp = struct.pack("!HHHH", dest_port, dest_port, 8 + len(payload), 0) + payload
        payload = udp
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident & 0xffff,
                     0, 64, proto, 0, IP_STA, IP_AP)
    ip = ip[:10] + struct.pack("!H", checksum(ip)) + ip[12:]
    return ip + payload


def a6_packet(kind, payload):
    if len(payload) > 65535:
        raise ValueError("A6 payload too long")
    return b"\xa6" + bytes((kind,)) + struct.pack("<H", len(payload)) + payload


class A6Parser:
    """Incremental parser for QEMU's 4-byte A6 envelope."""
    def __init__(self):
        self.buffer = bytearray()

    def feed(self, data):
        self.buffer.extend(data)
        result = []
        while True:
            pos = self.buffer.find(b"\xa6")
            if pos < 0:
                self.buffer.clear()
                break
            del self.buffer[:pos]
            if len(self.buffer) < 4:
                break
            size = int.from_bytes(self.buffer[2:4], "little")
            if len(self.buffer) < size + 4:
                break
            result.append((self.buffer[1], bytes(self.buffer[4:size + 4])))
            del self.buffer[:size + 4]
        return result


def _ieee_data(frame, ap, body, ethertype=b"\x88\x8e"):
    hdr = struct.pack("<HH", 0x0108, 0) + ap + STA + ap + struct.pack("<H", 0x30)
    return hdr + bytes.fromhex("aaaa03000000") + ethertype + body


def _mgmt(fc, ap, body):
    return struct.pack("<HH", fc, 0) + ap + STA + ap + struct.pack("<H", 0x10) + body


class Station:
    """Minimal station handshake copied from the audited station_run04 probe."""
    def __init__(self, sock, log, ssid, psk):
        self.sock, self.log = sock, log
        self.ssid, self.psk = ssid, psk
        self.parser = A6Parser()
        self.ap = None
        self.iface = 1
        self.snonce = os.urandom(32)
        self.ptk = None
        self.m1_seen = False
        self.m3_seen = False
        self.sent_m4 = False
        self.auth_sent = False
        self.assoc_sent = False

    def send(self, frame, link=0, enc=0):
        payload = bytes((self.iface, link, enc, 210)) + frame
        self.sock.sendall(a6_packet(1, payload))

    def rx(self, timeout):
        self.sock.settimeout(timeout)
        try:
            data = self.sock.recv(65536)
        except socket.timeout:
            return
        if not data:
            raise ConnectionError("QEMU Wi-Fi chardev closed")
        for kind, p in self.parser.feed(data):
            self.process(kind, p)
            if kind != 1 or len(p) < 10:
                continue
            f = p[4:]
            marker = f.find(bytes.fromhex("aaaa03000000888e"))
            if marker >= 0:
                e = f[marker + 8:]
                if len(e) >= 99:
                    self._key(e)

    def process(self, kind, p):
        if kind == 2 and len(p) > 40 and p[:1] == b"C" and p[3:5] == b"\x02\x10" and p[11:13] == b"\x80\x00":
            self.ap = p[21:27]

    def _key(self, e):
        info = int.from_bytes(e[5:7], "big")
        if info == 0x008a:
            self.m1_seen = True
            self.log("wpa_m1_seen", key_info=info)
            if not self.assoc_sent:
                return
            ctx = min(self.ap, STA) + max(self.ap, STA) + min(e[17:49], self.snonce) + max(e[17:49], self.snonce)
            pmk = hashlib.pbkdf2_hmac("sha1", self.psk, self.ssid, 4096, 32)
            self.ptk = b"".join(hmac.new(pmk, b"Pairwise key expansion\0" + ctx + bytes((i,)), hashlib.sha1).digest() for i in range(4))[:64]
            self._reply(e, 0x010a, bytes.fromhex("30140100000fac040100000fac040100000fac020000"))
        elif self.ptk and (info & 0x01c0) == 0x01c0:
            c = bytearray(e); mic = bytes(c[81:97]); c[81:97] = bytes(16)
            if hmac.compare_digest(mic, hmac.new(self.ptk[:16], c, hashlib.sha1).digest()[:16]):
                self.m3_seen = True
                self.log("wpa_m3_mic_valid", key_info=info)
                self._reply(e, 0x030a)
                self.sent_m4 = True
                self.log("wpa_m4_sent", verified=True)

    def _reply(self, e, info, keydata=b""):
        body = bytearray(e[:99]); body[5:7] = struct.pack(">H", info)
        body[17:49] = self.snonce if info == 0x010a else bytes(32)
        body[49:97] = bytes(48); body[97:99] = struct.pack(">H", len(keydata)); body += keydata
        body[2:4] = struct.pack(">H", len(body) - 4)
        body[81:97] = hmac.new(self.ptk[:16], body, hashlib.sha1).digest()[:16]
        self.send(_ieee_data(self.ap, self.ap, body))

    def establish(self, deadline):
        while time.monotonic() < deadline and self.ap is None:
            self.rx(.2)
        if self.ap is None:
            raise TimeoutError("No AP beacon seen on Wi-Fi chardev")
        # Recipient registration routes TX ACKs; this does not assert link_up.
        model = bytes((1, self.iface, 1, 0)) + STA + self.ap
        self.sock.sendall(a6_packet(3, model))
        self.send(_mgmt(0xb0, self.ap, struct.pack("<HHH", 0, 1, 0)), 1)
        self.auth_sent = True
        # Match audited run04 ordering: authenticate, associate, then complete WPA2.
        ies = bytes((0, len(self.ssid))) + self.ssid + bytes.fromhex("01088c129824b048606c30140100000fac040100000fac020000")
        self.send(_mgmt(0x0000, self.ap, struct.pack("<HH", 0x11, 10) + ies), 1)
        self.assoc_sent = True
        end = min(deadline, time.monotonic() + 8)
        while time.monotonic() < end and not self.sent_m4:
            self.rx(.2)
        if not self.m1_seen or not self.m3_seen or not self.sent_m4:
            raise TimeoutError("WPA2 not verified: expected M1, MIC-valid M3, and M4 response")
        self.log("wpa_handshake", verified=True, m1_seen=self.m1_seen,
                 m3_mic_valid=self.m3_seen, m4_sent=self.sent_m4)
        # Existing probe checks connectivity via ARP and ICMP after M4.
        arp = struct.pack("!HHBBH", 1, 0x800, 6, 4, 1) + STA + IP_STA + bytes(6) + IP_AP
        self.send(_ieee_data(self.ap, self.ap, arp, b"\x08\x06"), 1, 3)
        nonce = os.urandom(16)
        icmp = struct.pack("!BBHHH", 8, 0, 0, 0x514d, 1) + nonce
        icmp = icmp[:2] + struct.pack("!H", checksum(icmp)) + icmp[4:]
        self.send(_ieee_data(self.ap, self.ap, ipv4_udp(icmp, 1234, proto=1), b"\x08\x00"), 1, 3)
        rtcp = bytes.fromhex("85cc0003514d00010000000012345678")
        self.send(_ieee_data(self.ap, self.ap, ipv4_udp(rtcp, 1235, dest_port=5013), b"\x08\x00"), 1, 3)


def ffmpeg_path():
    path = PROBE / "tools" / "ffmpeg-9.1-essentials_build" / "bin" / "ffmpeg.exe"
    if not path.is_file():
        raise FileNotFoundError("Portable probe ffmpeg not found: %s" % path)
    return path


def capture_desktop(seconds, out_path, log_path):
    # Strictly bounded desktop capture, file-backed stderr, no stdout pipe.
    args = [str(ffmpeg_path()), "-hide_banner", "-y", "-f", "gdigrab", "-framerate", "10",
            "-draw_mouse", "1", "-i", "desktop", "-t", str(seconds), "-vf",
            "scale=848:480:force_original_aspect_ratio=decrease,pad=848:480:(ow-iw)/2:(oh-ih)/2",
            "-an", "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
            "-profile:v", "baseline", "-pix_fmt", "yuv420p", "-b:v", "160k", "-maxrate", "200k",
            "-bufsize", "200k", "-g", "1", "-bf", "0", "-x264-params", "aud=1:repeat-headers=1",
            "-f", "h264", str(out_path)]
    with open(log_path, "wb") as log:
        subprocess.run(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=log,
                       check=True, timeout=seconds + 20)


def load_credentials(path):
    """Load local JSON {\"ssid\": ..., \"psk\": ...}; never log secret values."""
    with open(path, "r", encoding="utf-8") as f:
        cfg = json.load(f)
    ssid, psk = cfg.get("ssid"), cfg.get("psk")
    if not isinstance(ssid, str) or not 1 <= len(ssid.encode("utf-8")) <= 32:
        raise ValueError("credentials JSON requires an SSID of 1..32 UTF-8 bytes")
    if not isinstance(psk, str) or not 8 <= len(psk) <= 63:
        raise ValueError("credentials JSON requires a WPA2 passphrase of 8..63 characters")
    return ssid.encode("utf-8"), psk.encode("utf-8")


def run(args):
    if not args.credentials_file:
        raise ValueError("--credentials-file is required; no default credentials are embedded")
    ssid, psk = load_credentials(args.credentials_file)
    if not 1 <= args.seconds <= 60:
        raise ValueError("--seconds must be between 1 and 60")
    if args.wifi_port <= 0 or args.wifi_port > 65535:
        raise ValueError("--wifi-port must be 1..65535")
    log_path = Path(args.log) if args.log else Path("desktop_cast.log")
    def log(event, **fields):
        with log_path.open("a", encoding="utf-8") as f:
            f.write(json.dumps({"time": time.time(), "event": event, **fields}) + "\n")
    if args.desktop:
        limited = min(args.seconds, 3)
        source = Path(args.source_file) if args.source_file else Path("desktop_cast_capture.h264")
        capture_desktop(limited, source, str(log_path) + ".ffmpeg.log")
        log("desktop_capture", seconds=limited, limited=True, file=str(source))
    else:
        if not args.source_file:
            raise ValueError("provide --source-file or choose --desktop")
        source = Path(args.source_file)
        if not source.is_file():
            raise FileNotFoundError(source)
    units = access_units(source.read_bytes())
    with socket.create_connection(("127.0.0.1", args.wifi_port), timeout=5) as sock:
        station = Station(sock, log, ssid, psk)
        # Allow up to 20s for AP boot/authentication independently of media duration.
        station.establish(time.monotonic() + 20)
        log("navigation_control", sent=False, reason="no confirmed GUI-origin serial/control path")
        # Replay source access units cyclically for the requested bounded duration.
        started = time.monotonic()
        seq = 0
        frame = 0
        while time.monotonic() - started < args.seconds:
            au = units[frame % len(units)]
            packets = rtp_packets(au, frame, seq=seq)
            for packet in packets:
                ip = ipv4_udp(packet, frame, dest_port=5012)
                station.send(_ieee_data(station.ap, station.ap, ip, b"\x08\x00"), 1, 3)
            seq += len(packets)
            frame += 1
            next_frame = started + frame / 10.0
            time.sleep(max(0, min(.1, next_frame - time.monotonic())))
        log("stream_finished", frames=frame, duration_seconds=round(time.monotonic() - started, 3),
            source_sha256=hashlib.sha256(source.read_bytes()).hexdigest(),
            navigation_accepted=False, guest_a7_logs_available=False)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--wifi-port", required=True, type=int, help="existing QEMU Wi-Fi chardev TCP port (localhost only)")
    p.add_argument("--credentials-file", help="local JSON file with ssid and psk; secret is not passed on command line")
    p.add_argument("--controls-file", help="deprecated/ignored; GUI controls are never written")
    p.add_argument("--log", help="JSONL activity log (local file)")
    p.add_argument("--seconds", type=int, default=10, help="stream duration, 1..60 seconds")
    p.add_argument("--source-file", help="existing Annex-B H.264 input for deterministic runs")
    p.add_argument("--desktop", action="store_true", help="capture desktop with portable ffmpeg for at most 3 seconds")
    a = p.parse_args(argv)
    if a.controls_file:
        print("NOTE: --controls-file is ignored; no GUI-owned file is modified.")
    try:
        run(a)
    except (OSError, ValueError, TimeoutError, ConnectionError) as exc:
        p.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
