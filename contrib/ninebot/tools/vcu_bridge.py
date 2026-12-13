#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
vcu_bridge.py --- play the VCU (vehicle-bus node 0x01) for the bes2003-tft
dashboard, and/or relay the bus to a real/emulated gd32-dis instance.

Why this exists
---------------
docs/system/arm/ninebot.rst (lines 111-117):

    Vehicle bus frames look like ``5A A5 len src dst cmd index data.. ck16``,
    where ``ck16 = ~sum(len..data)`` in little endian.  The dashboard is node
    0x23 and the VCU is node 0x01.  The AP firmware only starts the A7 cores and
    the UI after a VCU has answered on this port.  Something must therefore
    play the VCU on serial2: the ``gd32-dis`` machine plus a bridge, or a
    script.

This is that script.  It parses/logs both directions in hex, answers the
register reads the dashboard performs against node 0x01, and can relay to a
gd32-dis ``-serial1`` (USART5, "link to the TFT") endpoint.

Framing (verified against the two places where the qemu sources spell it out)
----------------------------------------------------------------------------
    [0]      0x5A                sync
    [1]      0xA5                sync
    [2]      len                 number of DATA bytes (0..255)
    [3]      src                 bus node id
    [4]      dst                 bus node id
    [5]      cmd                 command code (see below)
    [6]      index               register index (8 bit on the wires we know;
                                 the device config also uses 9-bit indexes
                                 0x141/0x14F/0x178/0x179 -> see note below)
    [7..]    data[len]
    [7+len]  ck16 low
    [8+len]  ck16 high
    total = 9 + len bytes
    ck16 = ~(sum of bytes [2 .. 6+len]) & 0xFFFF, little endian

Anchors for that layout:
  * gd32_dis.c:39-41 documents the key-word frame the VCU sends to the TFT:
        write-without-ack of TFT register 0x61:
            5A A5 02 01 23 03 61 lo hi ck_lo ck_hi        (11 bytes)
    => len is exactly the data length, and the frame is 9+len bytes long.
  * The TFT firmware log (work/caiping_unpacked/logs/all_logs.txt, from the
    real dashboard dump) contains one truncated capture:
        iot_write_ack: 5A A5 19 23 08 05 A0 00 B4 C1 8D 28 93 21 32 69 1E 0x...
    => len=0x19, src=0x23 (TFT), dst=0x08, cmd=0x05, index=0xA0, data starts
       00 B4 C1 8D 28 93 21 32 69 1E.  `--self-test` re-parses this prefix.
    The checksum bytes were cut off by the log buffer, so ck16 itself could
    NOT be validated against a real full frame offline.  It is implemented
    exactly as the documentation states and round-trip tested; that limit is
    restated in IMAGE_REPORT.md.

Command codes (from the device configuration, NOT guessed)
----------------------------------------------------------
work/MzMIX_cfg/code__device_commands.json begins with

    "defaultConfigs":{"cmd_writeNR":3,"cmd_writeACK":5,"cmd_readACK":4,
                      "cmd_read":1,"cmd_write":2}

and the same table contains a VCU-targeted register with proto "AA55"
(`rBoolVcu_14F`, s_index 335) plus a variant that overrides the command code
to 6 (`setBoolVcu06_14F`).  So: 1=read, 2=write, 3=writeNR, 4=readACK,
5=writeACK, 6=special write.  The 0x23/0x01 node ids are corroborated by
`dash_map.txt` (`tft(s35/r35)` = 0x23, `dis(s1/r1)` = 0x01).

Register table
--------------
`vcu_registers.json` (written by build_images.py from the command table) is
the data-driven response table: per node, per register index, the register
name and the reply length the App expects (s_data).  The *values* are not
recoverable offline (the dashboard firmware that would reveal what the TFT
reads is AES-encrypted), so they default to zeros / ASCII placeholders and can
be overridden with --set and --table.  This is stated loudly in --help and in
the report.  Answering with the right *lengths* is what keeps a length-checking
parser happy; the values are best-effort.

Usage
-----
    # 1) dashboard only, bridge is the VCU (QEMU connects out to us)
    qemu-system-arm -M bes2003-tft,flash0=flash0_16M.bin,flash1=flash1_16M.bin \
        -display none -monitor none -serial file:console.log -serial null \
        -serial tcp:127.0.0.1:4602 -serial null
    python vcu_bridge.py --listen-port 4602 --log bus.log

    # 2) dashboard is the TCP server instead (e.g. the doc's own command line)
    python vcu_bridge.py --dashboard-port 4602

    # 3) dashboard + real/emulated gd32-dis (pure relay, both directions)
    python vcu_bridge.py --listen-port 4602 --upstream-port 7002

    # 4) offline: replay a recorded capture through the responder
    python vcu_bridge.py --replay capture.hex --verbose

    # 5) offline: unit-test the codec + responder + the real captured prefix
    python vcu_bridge.py --self-test

stdlib only.
"""

import argparse
import json
import os
import socket
import struct
import sys
import threading
import time

SYNC = b"\x5a\xa5"
NODE_VCU = 0x01        # gd32-dis / DIS board   (dash_map.txt: dis(s1/r1))
NODE_TFT = 0x23        # dashboard              (dash_map.txt: tft(s35/r35))

CMD_NAMES = {
    0x01: "read",
    0x02: "write",
    0x03: "writeNR",
    0x04: "readACK",
    0x05: "writeACK",
    0x06: "write6",
    # Seen in the 2025 device dump. Their meaning was established only by
    # emulated-firmware A/B tests, not a real bidirectional VCU capture.
    0x91: "vendorRead?",
    0x94: "vendorReadACK?",
}

HDR = 7                # sync(2) + len + src + dst + cmd + index
FRAME_MIN = HDR + 2

DEFAULT_TABLE = {
    "source": "built-in defaults (vcu_registers.json not found)",
    "defaults": {"cmd_read": 1, "cmd_write": 2, "cmd_writeNR": 3,
                 "cmd_readACK": 4, "cmd_writeACK": 5},
    "protocol": "AA55",
    "registers": {
        "0x01": {   # the VCU / DIS board, node 0x01
            "16": {"name": "rSN", "len": 14},
            "26": {"name": "rDisV", "len": 2},
            "28": {"name": "rAlarm", "len": 2},
            "37": {"name": "rLeftMileage", "len": 2},
            "38": {"name": "rSpeed", "len": 2},
            "40": {"name": "rMCUV", "len": 2},
            "48": {"name": "rBms1V", "len": 2},
            "49": {"name": "rBms2V", "len": 2},
            "50": {"name": "rBms3V", "len": 2},
            "61": {"name": "rBFGV", "len": 2},
            "76": {"name": "rEcuV", "len": 2},
            "80": {"name": "rDisPN", "len": 14},
            "93": {"name": "rCHGV", "len": 2},
            "117": {"name": "rWarn", "len": 2},
            "147": {"name": "rLimitSpeed", "len": 2},
            "177": {"name": "rVrlaVoltage", "len": 2},
            "181": {"name": "rBattery", "len": 2},
            "183": {"name": "rMileage", "len": 4},
            "189": {"name": "rPower", "len": 2},
            "218": {"name": "rCPUId", "len": 12},
            "321": {"name": "rInfoBool3", "len": 2},
            "335": {"name": "rBoolVcu_14F", "len": 2},
            "376": {"name": "rSmartSpeakerStatus", "len": 2},
            "377": {"name": "rSmartSpeakerVersion", "len": 2},
        },
        "0x23": {   # the dashboard, node 0x23 (for completeness)
            "5": {"name": "tft_reg05", "len": 2},
            "97": {"name": "tft_keyword", "len": 2},
            "165": {"name": "rPackLost", "len": 2},
        },
    },
}


# ---------------------------------------------------------------------------
# frame codec
# ---------------------------------------------------------------------------


def ck16(payload_with_len):
    """ck16 = ~(sum of the bytes from the length byte through the last data
    byte) & 0xFFFF.  Docs: 'ck16 = ~sum(len..data)'."""
    return (~sum(payload_with_len)) & 0xFFFF


def encode(src, dst, cmd, index, data=b""):
    assert 0 <= len(data) <= 255, "data length must fit the len byte"
    assert 0 <= src <= 0xFF and 0 <= dst <= 0xFF
    assert 0 <= cmd <= 0xFF
    assert 0 <= index <= 0xFFFF, "index is 8-bit on the wire"
    if index > 0xFF:
        raise ValueError("index 0x%X does not fit the single index byte of the "
                         "documented frame layout" % index)
    body = bytes([len(data), src, dst, cmd, index]) + bytes(data)
    c = ck16(body)
    return SYNC + body + struct.pack("<H", c)


def peek_header(buf):
    """Parse the fixed header of a possibly truncated frame."""
    if len(buf) < HDR:
        return None
    ln = buf[2]
    total = 9 + ln
    h = {
        "len": ln,
        "src": buf[3],
        "dst": buf[4],
        "cmd": buf[5],
        "index": buf[6],
        "total": total,
        "complete": len(buf) >= total,
        "data": bytes(buf[7:7 + ln]) if len(buf) >= 7 + ln else bytes(buf[7:]),
    }
    return h


def describe(h):
    return "len=%d src=0x%02x dst=0x%02x cmd=0x%02x(%s) index=0x%02x" % (
        h["len"], h["src"], h["dst"], h["cmd"], CMD_NAMES.get(h["cmd"], "?"), h["index"])


class FrameParser:
    """Incremental, resynchronising parser.  Handles byte-at-a-time feeds,
    several frames in one chunk, and garbage between frames."""

    def __init__(self):
        self.buf = bytearray()
        self.errors = 0

    def feed(self, chunk):
        self.buf += chunk
        out = []
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                # keep a trailing 0x5A in case 0xA5 arrives next
                if self.buf and self.buf[-1] == SYNC[0]:
                    self.buf = self.buf[-1:]
                else:
                    self.buf.clear()
                break
            if i:
                del self.buf[:i]          # drop garbage
            if len(self.buf) < HDR:
                break
            ln = self.buf[2]
            total = 9 + ln
            if len(self.buf) < total:
                break
            frame = bytes(self.buf[:total])
            want = ck16(frame[2:7 + ln])
            got = frame[7 + ln] | (frame[8 + ln] << 8)
            if want != got:
                self.errors += 1
                del self.buf[:1]      # not a frame after all: resync
                continue
            del self.buf[:total]
            out.append(frame)
        return out

    @staticmethod
    def decode(frame):
        h = peek_header(frame)
        return h


class LooseParser(FrameParser):
    """Like FrameParser but trusts the length byte: used by --replay-loose for
    captures whose checksum bytes were cut off by a firmware log buffer or a
    serial sniffer, which is exactly what the one offline capture looks like."""

    def __init__(self):
        FrameParser.__init__(self)
        self.bad_ck = 0

    def feed(self, chunk):
        self.buf += chunk
        out = []
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                if self.buf and self.buf[-1] == SYNC[0]:
                    self.buf = self.buf[-1:]
                else:
                    self.buf.clear()
                break
            if i:
                del self.buf[:i]
            if len(self.buf) < HDR:
                break
            ln = self.buf[2]
            total = 9 + ln
            if len(self.buf) < total:
                break
            frame = bytes(self.buf[:total])
            want = ck16(frame[2:7 + ln])
            got = frame[7 + ln] | (frame[8 + ln] << 8)
            if want != got:
                self.bad_ck += 1
            del self.buf[:total]
            out.append(frame)
        return out


# ---------------------------------------------------------------------------
# responder
# ---------------------------------------------------------------------------


class Responder:
    def __init__(self, table, values=None, verbose=False, log=None,
                 default_len=2, ack_writes=True, ack_write_nr=False,
                 experimental_bootstrap=False, simulate_power_on=False,
                 controls_file=None):
        self.table = table
        self.experimental_bootstrap = experimental_bootstrap
        self.simulate_power_on = simulate_power_on
        self.power_on_sent = False
        self.telemetry = None
        if controls_file:
            from offline_telemetry import OfflineTelemetry
            self.telemetry = OfflineTelemetry(controls_file, encode, self._log)
        self.values = dict(values or {})
        self.verbose = verbose
        self.log = log
        self.default_len = default_len
        self.ack_writes = ack_writes
        self.ack_write_nr = ack_write_nr
        self.stats = {"read": 0, "write": 0, "written": 0, "unknown": 0, "acked": 0}

    # -- table helpers -----------------------------------------------------
    def regs_for(self, node):
        return self.table.get("registers", {}).get("0x%02x" % node, {})

    def reg(self, node, index):
        return self.regs_for(node).get(str(index))

    def value_for(self, node, index):
        key = "%02x:%02x" % (node, index)
        if key in self.values:
            return self.values[key]
        reg = self.reg(node, index)
        n = reg["len"] if reg else self.default_len
        name = (reg or {}).get("name", "")
        if n == 14:
            # SN/PN style registers: ASCII, 14 bytes (App: "toPn, 0, 14")
            return b"0" * 14
        if n == 12:
            return b"\x00" * 12
        if name.endswith("V") or "Version" in name:
            return struct.pack("<H", 0x0001) + b"\x00" * max(0, n - 2)
        return b"\x00" * n

    # -- frame handling ----------------------------------------------------
    def handle(self, frame):
        """Return a list of response frames (bytes) for one parsed frame."""
        h = peek_header(frame)
        assert h is not None
        cmd, src, dst, index, data = h["cmd"], h["src"], h["dst"], h["index"], h["data"]
        replies = []

        if dst != NODE_VCU:
            # traffic for another node: the bridge only plays 0x01
            if self.verbose:
                self._log("  (not for VCU, %s)" % describe(h))
            return replies

        if cmd == 0x02 and index == 0xfd and self.telemetry:
            # Subscription ACK is special: index FD, [topic,status], not
            # the boot write ACK and not an echo of the request's period byte.
            return self.telemetry.subscribe(src, data)
        if cmd == 0x91 and self.experimental_bootstrap and index in (0x84, 0x50):
            # QEMU-only, opt-in experiment. The actual device boot log reports
            # VCU ctl bool=0x2000, and a firmware-side parser at 0x0C1AF520
            # recognizes a 0x94 reply for index 0x84. No real VCU UART reply
            # capture exists, so these bytes must not become normal defaults.
            value = (b"\x00\x20" if index == 0x84 else
                     bytes.fromhex("b4 c1 8c e8 93 21 32 69 1e 0d 16 0d 58 32 73 34"))
            replies.append(encode(NODE_VCU, src, 0x94, index, value))
            self._log("  [experiment] vendor 0x91 index=0x%02X -> 0x94, %s" %
                      (index, value.hex()))
        elif cmd == 0x01:                                     # read
            self.stats["read"] += 1
            reg = self.reg(NODE_VCU, index)
            value = self.value_for(NODE_VCU, index)
            if reg is None:
                self.stats["unknown"] += 1
                self._log("  [warn] read of unknown VCU register 0x%02X; answering "
                          "%d placeholder byte(s)" % (index, len(value)))
            replies.append(encode(NODE_VCU, src, 0x04, index, value))
        elif cmd in (0x02, 0x03):                           # write / writeNR
            self.stats["write"] += 1
            reg = self.reg(NODE_VCU, index)
            self.values["%02x:%02x" % (NODE_VCU, index)] = bytes(data)
            self.stats["written"] += 1
            self._log("  VCU register 0x%02X%s := %s" % (
                index, " (" + reg["name"] + ")" if reg else " (unknown)", data.hex()))
            if (cmd == 0x02 and self.ack_writes) or (cmd == 0x03 and self.ack_write_nr):
                if self.experimental_bootstrap and src == NODE_TFT and index == 0x84:
                    # Proven against this emulated 2025 TFT AP: synchronous
                    # write expects cmd5, one data byte = original register,
                    # header index = status (zero means success). The previous
                    # payload echo was parsed but never completed the call.
                    # No real VCU wire capture exists: keep this opt-in.
                    replies.append(encode(NODE_VCU, src, 0x05, 0, bytes([index])))
                else:
                    # Preserve established/default behaviour for other peers.
                    replies.append(encode(NODE_VCU, src, 0x05, index, bytes(data)))
                self.stats["acked"] += 1
        elif cmd in (0x04, 0x05):
            self._log("  ack from 0x%02x for index 0x%02X: %s" % (src, index, data.hex()))
        else:
            self.stats["unknown"] += 1
            self._log("  [warn] unknown command 0x%02X on VCU register 0x%02X" % (cmd, index))
        # Offline-only ignition simulation: a TFT boot notification is not
        # an ignition command. The VCU must independently write TFT mode 0x25.
        # Supplied by the device owner and A/B verified with original 0.2.2.3:
        # 5A A5 02 01 23 02 25 01 00 B1 FF triggers AP power_on -> A7 -> UI.
        if (self.simulate_power_on and not self.power_on_sent and
                src == NODE_TFT and dst == NODE_VCU and cmd == 0x02 and
                index == 0x84 and data == b"\x01\x00"):
            replies.append(encode(NODE_VCU, NODE_TFT, 0x02, 0x25, b"\x01\x00"))
            self.power_on_sent = True
            self._log("  [offline power] TFT mode 0x25 := 1 (ignition on)")
        return replies

    def _log(self, msg):
        if self.log:
            self.log(msg)


# ---------------------------------------------------------------------------
# hex logging
# ---------------------------------------------------------------------------


def hexdump(b):
    return " ".join("%02X" % x for x in b)


class Logger:
    def __init__(self, path=None, verbose=True):
        self.verbose = verbose
        self.fh = open(path, "w", encoding="utf-8") if path else None
        self.lock = threading.Lock()
        self.t0 = time.time()

    def __call__(self, tag, payload, note=""):
        if not payload and not note:
            return
        line = "[%8.3f] %-8s %s%s" % (time.time() - self.t0, tag, hexdump(payload),
                                      ("   " + note) if note else "")
        with self.lock:
            if self.verbose:
                print(line, flush=True)
            if self.fh:
                self.fh.write(line + "\n")
                self.fh.flush()

    def close(self):
        if self.fh:
            self.fh.close()


# ---------------------------------------------------------------------------
# transports
# ---------------------------------------------------------------------------


def recv_loop(sock, on_bytes, stop):
    while not stop.is_set():
        try:
            data = sock.recv(4096)
        except socket.timeout:
            continue
        except OSError:
            break
        if not data:
            break
        on_bytes(data)


def run_listen(port, host, upstream_port, upstream_host, responder, log,
               verbose, stop, fallback=False):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(1)
    srv.settimeout(1.0)
    print("vcu_bridge: listening on %s:%d (dashboard connects here)" % (host, port), flush=True)
    while not stop.is_set():
        try:
            conn, peer = srv.accept()
        except socket.timeout:
            continue
        conn.settimeout(0.5)
        print("vcu_bridge: dashboard connected from %s:%d" % peer, flush=True)
        serve(conn, upstream_port, upstream_host, responder, log, verbose, stop, fallback)
        print("vcu_bridge: dashboard disconnected", flush=True)
        if stop.is_set():
            break
    srv.close()


def run_connect(port, host, upstream_port, upstream_host, responder, log,
                verbose, stop, fallback=False):
    while not stop.is_set():
        try:
            conn = socket.create_connection((host, port), timeout=5)
        except OSError as exc:
            print("vcu_bridge: cannot connect to dashboard %s:%d (%s); retrying"
                  % (host, port, exc), flush=True)
            stop.wait(2)
            continue
        conn.settimeout(0.5)
        print("vcu_bridge: connected to dashboard %s:%d" % (host, port), flush=True)
        serve(conn, upstream_port, upstream_host, responder, log, verbose, stop, fallback)
        print("vcu_bridge: dashboard link closed; reconnecting", flush=True)
        stop.wait(1)


def serve(conn, upstream_port, upstream_host, responder, log, verbose, stop,
          fallback=False):
    """Relay one dashboard connection; synthesize only without upstream or
    when explicitly allowed to fall back after upstream loss."""
    up = None
    if upstream_port:
        try:
            up = socket.create_connection((upstream_host, upstream_port), timeout=5)
            up.settimeout(0.5)
            print("vcu_bridge: upstream VCU connected %s:%d" % (upstream_host, upstream_port),
                  flush=True)
        except OSError as exc:
            print("vcu_bridge: upstream %s:%d unavailable (%s)%s"
                  % (upstream_host, upstream_port, exc,
                     "; acting as the VCU only" if fallback else "; closing dashboard link"),
                  flush=True)
            if not fallback:
                conn.close()
                return

    parser = FrameParser()
    stop_local = threading.Event()
    upstream_lost = threading.Event()

    def up_to_dash():
        while not stop_local.is_set() and not stop.is_set():
            try:
                data = up.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            log("VCU->TFT", data, "relayed")
            try:
                conn.sendall(data)
            except OSError:
                stop_local.set()
                return
        if not stop_local.is_set() and not stop.is_set():
            upstream_lost.set()
            if not fallback:
                stop_local.set()

    up_thread = None
    if up is not None:
        up_thread = threading.Thread(target=up_to_dash, daemon=True)
        up_thread.start()

    try:
        if responder.telemetry:
            conn.settimeout(0.05)
        while not stop.is_set() and not stop_local.is_set():
            # Controls never overlay a live upstream VCU. All UART writes in
            # simulator mode happen in this one loop, preserving frame atomicity.
            if responder.telemetry and up is None:
                for reply in responder.telemetry.tick():
                    log("VCU->TFT", reply, "offline control/telemetry")
                    try:
                        conn.sendall(reply)
                    except OSError:
                        return
            try:
                chunk = conn.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not chunk:
                break
            log("TFT->VCU", chunk, "raw")
            if up is not None and not upstream_lost.is_set():
                try:
                    up.sendall(chunk)
                except OSError:
                    upstream_lost.set()
                    if not fallback:
                        break
            if upstream_port and upstream_lost.is_set() and not fallback:
                break
            for frame in parser.feed(chunk):
                h = peek_header(frame)
                log("  frame ", frame, describe(h))
                if up is not None and not upstream_lost.is_set():
                    continue
                for reply in responder.handle(frame):
                    log("VCU->TFT", reply, "synthetic " + describe(peek_header(reply)))
                    try:
                        conn.sendall(reply)
                    except OSError:
                        return
    finally:
        stop_local.set()
        if up is not None:
            try:
                up.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            up.close()
        try:
            conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        conn.close()
        if up_thread is not None:
            up_thread.join(timeout=1)


# ---------------------------------------------------------------------------
# self test
# ---------------------------------------------------------------------------


def self_test(table):
    ok = True

    def check(name, cond, detail=""):
        nonlocal ok
        ok = ok and bool(cond)
        print("  [%s] %-52s %s" % ("PASS" if cond else "FAIL", name, detail))
        return cond

    print("frame codec")
    frames = [
        (NODE_TFT, NODE_VCU, 0x01, 0x1A, b""),
        (NODE_TFT, NODE_VCU, 0x02, 0x93, b"\x19\x00"),
        (NODE_VCU, NODE_TFT, 0x03, 0x61, b"\x34\x12"),
        (NODE_VCU, NODE_TFT, 0x04, 0x50, b"0" * 14),
    ]
    for src, dst, cmd, idx, data in frames:
        f = encode(src, dst, cmd, idx, data)
        h = peek_header(f)
        check("round-trip %s" % describe(h),
              f[:2] == SYNC and h["src"] == src and h["dst"] == dst and
              h["cmd"] == cmd and h["index"] == idx and h["data"] == data,
              "%d bytes: %s" % (len(f), hexdump(f)))
        check("  length is 9+len and checksum verifies",
              len(f) == 9 + len(data) and
              ck16(f[2:7 + len(data)]) == (f[7 + len(data)] | (f[8 + len(data)] << 8)))

    print("documented VCU->TFT key-word frame (gd32_dis.c:39-41)")
    f = encode(NODE_VCU, NODE_TFT, 0x03, 0x61, b"\x00\x00")
    check("header bytes are 5A A5 02 01 23 03 61", f[:7] == bytes.fromhex("5aa50201230361"),
          hexdump(f))
    check("frame is 11 bytes", len(f) == 11, "%d" % len(f))

    print("real captured prefix (TFT log, iot_write_ack)")
    cap = bytes.fromhex("5aa519230805a000b4c18d28932132691e")
    h = peek_header(cap)
    check("len=0x19 src=0x23 dst=0x08 cmd=0x05 index=0xA0",
          (h["len"], h["src"], h["dst"], h["cmd"], h["index"]) == (0x19, 0x23, 0x08, 0x05, 0xA0),
          describe(h))
    check("data prefix is 00 B4 C1 8D 28 93 21 32 69 1E",
          h["data"].hex() == "00b4c18d28932132691e", h["data"].hex())
    check("truncated capture is reported incomplete (34 bytes expected)",
          h["complete"] is False and h["total"] == 9 + 0x19, "total=%d" % h["total"])

    print("incremental parser")
    p = FrameParser()
    a = encode(NODE_TFT, NODE_VCU, 1, 0x1A)
    b = encode(NODE_VCU, NODE_TFT, 4, 0x1A, b"\x01\x00")
    got = []
    for byte in a + b + b"\x00\x11\x22\x5a\x5a\x07" + b:
        got += p.feed(bytes([byte]))
    check("byte-at-a-time feed, two frames then garbage then one more", len(got) == 3,
          "parsed %d frames, %d resync error(s)" % (len(got), p.errors))
    p2 = FrameParser()
    got2 = p2.feed(a + a + b)
    check("three frames in one chunk", len(got2) == 3, "%d" % len(got2))

    print("responder")
    r = Responder(table)
    req = encode(NODE_TFT, NODE_VCU, 1, 26)                 # rDisV, 2 bytes
    reps = r.handle(req)
    check("read of rDisV(26) answered with readACK", len(reps) == 1 and reps[0][5] == 0x04,
          hexdump(reps[0]) if reps else "none")
    hh = peek_header(reps[0])
    check("  answer length follows the device config (2)", hh["len"] == 2, describe(hh))
    req = encode(NODE_TFT, NODE_VCU, 1, 80)                 # rDisPN, 14 bytes
    hh = peek_header(r.handle(req)[0])
    check("read of rDisPN(80) answered with 14 bytes", hh["len"] == 14, describe(hh))
    req = encode(NODE_TFT, NODE_VCU, 2, 0x93, b"\x19\x00")
    hh = peek_header(r.handle(req)[0])
    check("write(2) is acknowledged with writeACK echoing the value",
          hh["cmd"] == 0x05 and hh["data"] == b"\x19\x00", describe(hh))
    req = encode(NODE_TFT, NODE_VCU, 3, 0x61, b"\x08\x00")
    check("writeNR(3) is NOT acknowledged", r.handle(req) == [], "no reply (as documented)")
    req = encode(NODE_TFT, 0x08, 1, 0xA0)
    check("frame for another node is ignored", r.handle(req) == [])

    print("register table")
    regs = table.get("registers", {}).get("0x01", {})
    check("table has node 0x01", bool(regs), "%d registers" % len(regs))
    if regs:
        check("rDisV=26/2B, rDisPN=80/14B, rBFGV=61/2B",
              regs.get("26", {}).get("len") == 2 and regs.get("80", {}).get("len") == 14
              and regs.get("61", {}).get("len") == 2,
              "%s" % {k: regs[k] for k in ("26", "61", "80") if k in regs})
    print()
    print("self-test %s" % ("PASSED" if ok else "FAILED"))
    return 0 if ok else 1


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------


def load_table(path):
    if path is None:
        here = os.path.dirname(os.path.abspath(__file__))
        for cand in (os.path.join(here, "vcu_registers.json"),
                     os.path.join(os.getcwd(), "vcu_registers.json")):
            if os.path.isfile(cand):
                path = cand
                break
    if path and os.path.isfile(path):
        with open(path, "r", encoding="utf-8") as f:
            t = json.load(f)
        t.setdefault("registers", {})
        return t
    return DEFAULT_TABLE


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Play the VCU (node 0x01) for the bes2003-tft dashboard, "
                    "and/or relay the vehicle bus to a gd32-dis instance.",
        epilog="NOTE: the reply *lengths* come from the real device configuration "
               "(work/MzMIX_cfg/code__device_commands.json).  The reply *values* "
               "are NOT recoverable offline (the dashboard firmware is encrypted), "
               "so they default to zeros / ASCII placeholders; override them with "
               "--set, or point --table at a JSON file with your own values.")
    ap.add_argument("--listen-port", type=int,
                    help="listen here; the dashboard (QEMU) connects to us")
    ap.add_argument("--listen-host", default="127.0.0.1")
    ap.add_argument("--dashboard-port", type=int,
                    help="instead of listening, connect out to QEMU's serial2 server")
    ap.add_argument("--upstream-port", type=int,
                    help="gd32-dis serial1 TCP port to relay to (server mode)")
    ap.add_argument("--upstream-host", default="127.0.0.1")
    ap.add_argument("--fallback", action="store_true",
                    help="synthesize VCU replies if upstream cannot connect or disconnects")
    ap.add_argument("--experimental-bootstrap", action="store_true",
                    help="QEMU-only hypothesis: answer vendor 0x91 queries at indices "
                         "0x84/0x50 with 0x94 (NOT verified against real VCU wire data)")
    ap.add_argument("--simulate-power-on", action="store_true",
                    help="offline QEMU only: after TFT 0x84 boot notification, write "
                         "TFT mode 0x25=1 once; never use with a real vehicle")
    ap.add_argument("--controls-file", metavar="JSON", help="offline loopback QEMU only: read slider/key state JSON")
    ap.add_argument("--table", help="register table JSON (default: vcu_registers.json)")
    ap.add_argument("--set", action="append", default=[], metavar="NN:II=HEX",
                    help="override a reply value, e.g. --set 01:1a=0200")
    ap.add_argument("--replay", metavar="HEXFILE",
                    help="feed recorded bytes through the parser/responder (no sockets)")
    ap.add_argument("--replay-loose", action="store_true",
                    help="with --replay: trust the length byte and accept frames whose "
                         "checksum is missing/wrong (firmware logs often truncate it)")
    ap.add_argument("--log", metavar="FILE", help="also write the hex log here")
    ap.add_argument("--verbose", action="store_true", help="hex-log every frame")
    ap.add_argument("--quiet", action="store_true", help="only log frames, not raw chunks")
    ap.add_argument("--default-len", type=int, default=2,
                    help="reply length for registers missing from the table (default 2)")
    ap.add_argument("--no-ack-writes", action="store_true",
                    help="do not answer cmd=2 writes with a writeACK")
    ap.add_argument("--ack-write-nr", action="store_true",
                    help="also answer cmd=3 writeNR (real buses do not)")
    ap.add_argument("--self-test", action="store_true", help="offline codec/responder test")
    args = ap.parse_args(argv)

    if args.controls_file:
        if (args.upstream_port or args.listen_port or not args.dashboard_port or
                args.listen_host != "127.0.0.1" or args.upstream_host != "127.0.0.1"):
            ap.error("--controls-file requires a standalone localhost QEMU dashboard; no relay/listen mode")
        control = os.path.normcase(os.path.realpath(args.controls_file))
        protected = [__file__, args.table, args.log, args.replay]
        if (not control.endswith('.json') or any(p and os.path.normcase(os.path.realpath(p)) == control
                                                for p in protected)):
            ap.error("control JSON path conflicts with an input/log or is not .json")
    table = load_table(args.table)
    values = {}
    for spec in args.set:
        try:
            key, val = spec.split("=", 1)
            node, idx = key.split(":")
            values["%02x:%02x" % (int(node, 16), int(idx, 16))] = bytes.fromhex(val)
        except Exception:
            ap.error("bad --set %r, expected NN:II=HEX" % spec)

    print("vcu_bridge: register table from %s (%d node(s))" % (
        table.get("source", "?"), len(table.get("registers", {}))), flush=True)
    if "--set" not in sys.argv and not values:
        print("vcu_bridge: WARNING reply values are placeholders (see --help)", flush=True)

    if args.self_test:
        return self_test(table)

    responder = Responder(table, values,
                          default_len=args.default_len,
                          ack_writes=not args.no_ack_writes,
                          ack_write_nr=args.ack_write_nr,
                          experimental_bootstrap=args.experimental_bootstrap,
                          simulate_power_on=args.simulate_power_on,
                          controls_file=args.controls_file)

    if args.replay:
        log = Logger(args.log)
        data = parse_hex_file(args.replay)
        print("vcu_bridge: replaying %d byte(s) from %s" % (len(data), args.replay), flush=True)
        log("REPLAY", data, "input")
        parser = LooseParser() if args.replay_loose else FrameParser()
        frames = parser.feed(data)
        print("vcu_bridge: %d frame(s) parsed%s" % (
            len(frames), ", %d with bad checksum (loose mode)" % parser.bad_ck
            if getattr(parser, "bad_ck", 0) else ""), flush=True)
        for frame in frames:
            h = peek_header(frame)
            log("  frame ", frame, describe(h))
            for reply in responder.handle(frame):
                log("VCU->TFT", reply, "synthetic " + describe(peek_header(reply)))
        if args.replay_loose and parser.buf:
            h = peek_header(bytes(parser.buf))
            if h:
                log("  partial", bytes(parser.buf),
                    "truncated capture: " + describe(h) +
                    " (need %d bytes, have %d)" % (h["total"], len(parser.buf)))
            else:
                log("  partial", bytes(parser.buf), "not enough bytes for a header")
        print("vcu_bridge: stats %s" % responder.stats, flush=True)
        log.close()
        return 0

    if not args.listen_port and not args.dashboard_port:
        ap.error("give --listen-port or --dashboard-port (or --self-test / --replay)")

    log = Logger(args.log, verbose=True)
    stop = threading.Event()
    try:
        if args.dashboard_port:
            run_connect(args.dashboard_port, args.listen_host, args.upstream_port,
                        args.upstream_host, responder, log, args.verbose, stop,
                        args.fallback)
        else:
            run_listen(args.listen_port, args.listen_host, args.upstream_port,
                       args.upstream_host, responder, log, args.verbose, stop,
                       args.fallback)
    except KeyboardInterrupt:
        print("\nvcu_bridge: interrupted", flush=True)
    finally:
        stop.set()
        print("vcu_bridge: stats %s" % responder.stats, flush=True)
        log.close()
    return 0


def parse_hex_file(path):
    import re
    out = bytearray()
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            line = re.sub(r"0x", "", line, flags=re.I)
            line = re.sub(r"[^0-9A-Fa-f]", "", line)
            if len(line) % 2:
                line = line[:-1]
            out += bytes.fromhex(line)
    return bytes(out)


if __name__ == "__main__":
    sys.exit(main())
