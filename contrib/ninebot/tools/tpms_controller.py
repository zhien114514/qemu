"""Offline TPMS HCI controller for QEMU's BES bt-chardev (stdlib only).

Run alongside QEMU's loopback socket server; this process opens no Bluetooth
hardware and never accesses guest RAM or the VCU serial link. Bind the fixed
MACs through the existing VCU bridge (dst=0x04, index=0x80/0x83). Only the
resulting guest HCI accept-list and scan commands enable advertisements.
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import select
import socket
import struct
import time

FRONT_MAC = "123456789ABC"
REAR_MAC = "22446688AACC"
MACS = {"front": FRONT_MAC, "rear": REAR_MAC}


def frame(channel: int, packet: bytes) -> bytes:
    return b"\xa5" + bytes([channel]) + struct.pack("<H", len(packet)) + packet


def command_complete(opcode: int, result: bytes = b"", status: int = 0) -> bytes:
    return bytes([4, 14, 4 + len(result), 1, opcode & 255, opcode >> 8, status]) + result


def mac_bytes(mac: str) -> bytes:
    """Convert a displayed address to HCI little-endian byte order."""
    if not isinstance(mac, str):
        raise ValueError("MAC must be text")
    compact = mac.replace(":", "").replace("-", "")
    if len(compact) != 12:
        raise ValueError("MAC must contain six octets")
    try:
        address = bytes.fromhex(compact)
        if len(address) != 6:
            raise ValueError("MAC must contain six octets")
        return address[::-1]
    except ValueError as exc:
        raise ValueError("MAC must contain hexadecimal octets") from exc


def number(value, name: str, low: float, high: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (float, int)):
        raise ValueError(f"{name} must be a number")
    if not low <= value <= high or not math.isfinite(value):
        raise ValueError(f"{name} must be finite and within {low}..{high}")
    return value


def tire_payload(temp_c: float, pressure_bar: float) -> bytes:
    """Real 16-byte AD data; whole degrees C and 0.02 bar per wire unit."""
    temp_c = number(temp_c, "temperature", -40, 100)
    pressure_bar = number(pressure_bar, "pressure", 0, 5)
    data = bytearray.fromhex("02 01 06 0c ff 01 00 00 00 00 00 00 00 00 00 00")
    data[12] = 90
    data[13] = round(temp_c + 40)
    data[14] = round(pressure_bar / 0.02)
    data[15] = (~sum(data[11:15])) & 255
    return bytes(data)


def advertisement(channel: int, mac: bytes, data: bytes) -> bytes:
    # LE Advertising Report: one ADV_NONCONN_IND, public address, RSSI -42 dBm.
    report = bytes([2, 1, 3, 0]) + mac + bytes([len(data)]) + data + b"\xd6"
    return frame(channel, bytes([4, 0x3e, len(report)]) + report)


class FrameParser:
    def __init__(self):
        self.buffer = bytearray()

    def feed(self, data: bytes):
        self.buffer.extend(data)
        result = []
        while len(self.buffer) >= 4:
            if self.buffer[0] != 0xa5:
                raise ValueError("invalid bt-chardev frame marker")
            size = int.from_bytes(self.buffer[2:4], "little")
            if len(self.buffer) < size + 4:
                break
            result.append((self.buffer[1], bytes(self.buffer[4:size + 4])))
            del self.buffer[:size + 4]
        return result


class Controller:
    """Explicit subset of the probe's known HCI responses; unknowns are silent."""
    # Known setters present in the baseline guest initialization trace.
    SETTERS = {
        0x0c01: 8, 0x0c56: 1, 0x0c45: 1, 0x0c24: 3, 0x0c13: 248,
        0x0c52: 241, 0x080f: 2, 0x0c18: 2, 0x0c1a: 1,
        0x2001: 8, 0x2005: 6, 0x200b: 7, 0x2041: None,
        0x2035: 7, 0x2037: None, 0x2038: None, 0x2039: None,
        0xfc72: 7,
        # Observed BR/EDR connection attempt and cancel. Preserve the probe's
        # completion-only behavior: no physical peer or connection is invented.
        0x0405: 13, 0x0408: 6,
    }

    def __init__(self, log=None):
        self.log = log or (lambda **entry: None)
        self.ready = False
        self.scan_enabled = False
        self.channel = 0
        self.whitelist = set()
        self.controls = None

    def update_controls(self, controls):
        if not isinstance(controls, dict):
            raise ValueError("controls must be a JSON object")
        values = {}
        for tire, fixed_mac in MACS.items():
            if mac_bytes(controls.get(tire + "_mac", fixed_mac)) != mac_bytes(fixed_mac):
                raise ValueError(f"{tire}_mac is fixed at {fixed_mac}")
            pressure_key = tire + "_pressure_bar"
            temp_key = tire + "_tire_temp_c"
            values[pressure_key] = number(controls.get(pressure_key, 2.5), pressure_key, 0, 5)
            values[temp_key] = number(controls.get(temp_key, 25), temp_key, -40, 100)
        self.controls = values

    def response(self, channel: int, packet: bytes):
        if len(packet) < 4 or packet[0] != 1 or len(packet) != 4 + packet[3]:
            self.log(event="ignored_packet", packet=packet.hex())
            return None
        op = int.from_bytes(packet[1:3], "little")
        prm = packet[4:]
        if op == 0x0c03:
            if prm:
                return command_complete(op, status=0x12)
            self.ready = True
            self.scan_enabled = False
            self.whitelist.clear()
            self.channel = channel
            return command_complete(op)
        if not self.ready:
            self.log(event="ignored_before_reset", opcode=f"0x{op:04x}")
            return None
        results = {
            0x1001: bytes([8, 1, 0, 8, 255, 255, 1, 0]),
            0x1003: bytes.fromhex("ff fe 8f fe da 3f 5b 87"),
            0x1005: bytes.fromhex("fd 03 3c 08 00 04 00"),
            0x1009: bytes.fromhex("55 44 33 22 11 00"),
            0x0c14: b"BES virtual disconnected controller".ljust(248, b"\0"),
            0x2002: bytes.fromhex("fb 00 08"),
            0x2003: bytes.fromhex("01 10 00 00 00 00 00 00"),
            0x2007: b"\0", 0x200f: b"\x08",
            0x2018: bytes.fromhex("15 7c 4a 7f b9 79 37 9e"),
            0x201c: (0x3ffffffffff).to_bytes(8, "little"),
            0x202f: struct.pack("<4H", 251, 2120, 251, 2120),
            0x2036: b"\0", 0x203a: struct.pack("<H", 1650),
            0x203b: b"\x05",
            # Preserve the baseline guest's completion-only handling here.
            0x2025: b"",
        }
        if op == 0x1002:
            result = bytearray(64)
            for i, value in {14: 128, 25: 247, 26: 15, 27: 232, 28: 8, 34: 6, 36: 254, 37: 99}.items():
                result[i] = value
            return command_complete(op, bytes(result))
        if op == 0x1004:
            return command_complete(op, bytes([prm[0] if prm else 0]) + bytes(9))
        if op in results:
            return command_complete(op, results[op])
        if op in (0x2010, 0x2011, 0x2012):
            expected = 0 if op == 0x2010 else 7
            if len(prm) != expected or (prm and prm[0] not in (0, 1)):
                return command_complete(op, status=0x12)
            if op == 0x2010:
                self.whitelist.clear()
            elif op == 0x2011:
                if len(self.whitelist) >= 8 and (prm[0], prm[1:]) not in self.whitelist:
                    return command_complete(op, status=7)
                self.whitelist.add((prm[0], prm[1:]))
            else:
                self.whitelist.discard((prm[0], prm[1:]))
            self.log(event="whitelist", entries=[f"{kind}:{mac.hex()}" for kind, mac in sorted(self.whitelist)])
            return command_complete(op)
        if op in (0x200c, 0x2042):
            if len(prm) != (2 if op == 0x200c else 6) or prm[0] not in (0, 1):
                return command_complete(op, status=0x12)
            self.scan_enabled = bool(prm[0])
            self.channel = channel
            self.log(event="scan", enabled=self.scan_enabled, channel=channel)
            return command_complete(op)
        if op in self.SETTERS:
            expected = self.SETTERS[op]
            return command_complete(op, status=0 if expected is None or len(prm) == expected else 0x12)
        self.log(event="unknown_opcode", opcode=f"0x{op:04x}", packet=packet.hex())
        return None

    def advertisements(self):
        if not self.ready or not self.scan_enabled or self.controls is None:
            return []
        packets = []
        for tire, mac in MACS.items():
            address = mac_bytes(mac)
            if (0, address) in self.whitelist:
                payload = tire_payload(self.controls[tire + "_tire_temp_c"], self.controls[tire + "_pressure_bar"])
                packets.append(advertisement(self.channel, address, payload))
        return packets


def run(port: int, controls_file: Path, log_file: Path):
    with log_file.open("a", encoding="utf-8", buffering=1) as output:
        def log(**entry):
            output.write(json.dumps({"time": time.time(), **entry}) + "\n")

        log(event="start", port=port, controls_file=str(controls_file))
        while True:
            try:
                connection = socket.create_connection(("127.0.0.1", port), timeout=1)
            except OSError as exc:
                log(event="connect_retry", error=str(exc))
                time.sleep(1)
                continue
            log(event="connected")
            controller = Controller(log)
            parser = FrameParser()
            deadline = time.monotonic()
            try:
                with connection:
                    connection.settimeout(1)
                    while True:
                        now = time.monotonic()
                        if now >= deadline:
                            try:
                                controller.update_controls(json.loads(controls_file.read_text(encoding="utf-8-sig")))
                            except (OSError, ValueError, OverflowError) as exc:
                                log(event="controls_error", error=str(exc))
                            for packet in controller.advertisements():
                                connection.sendall(packet)
                                log(event="advertisement", frame=packet.hex())
                            deadline = now + 1
                        if select.select([connection], [], [], min(0.2, max(0, deadline - time.monotonic())))[0]:
                            chunk = connection.recv(65536)
                            if not chunk:
                                raise ConnectionError("QEMU closed bt-chardev")
                            for channel, packet in parser.feed(chunk):
                                log(event="guest_hci", channel=channel, packet=packet.hex())
                                reply = controller.response(channel, packet)
                                if reply is not None:
                                    connection.sendall(frame(channel, reply))
                                    log(event="controller_hci", channel=channel, packet=reply.hex())
            except (OSError, ValueError) as exc:
                log(event="disconnected", error=str(exc))
                time.sleep(1)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True, help="QEMU bt-chardev TCP port on 127.0.0.1")
    parser.add_argument("--controls-file", type=Path, required=True)
    parser.add_argument("--log", type=Path, required=True, help="append-only HCI JSONL log")
    args = parser.parse_args(argv)
    if not 1 <= args.port <= 65535:
        parser.error("--port must be within 1..65535")
    try:
        run(args.port, args.controls_file, args.log)
    except KeyboardInterrupt:
        return 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
