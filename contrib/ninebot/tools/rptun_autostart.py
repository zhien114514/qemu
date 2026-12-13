#!/usr/bin/env python3
"""Offline QEMU UART0 console relay and opt-in RPTUN start.

Connect only to a loopback QEMU serial0 TCP server, mirror guest output to a
log file, and send exactly one guest-shell command after a NuttShell prompt.
Do not point this program at a physical UART or an arbitrary TCP service.
"""
import argparse
import pathlib
import socket
import sys
import time

COMMAND = b"rptun start /dev/rptun/audio\r\n"


def run(port, logfile, timeout=40):
    path = pathlib.Path(logfile)
    path.parent.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    sock = None
    while time.monotonic() - start < timeout:
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=1)
            break
        except OSError:
            time.sleep(.2)
    if sock is None:
        raise RuntimeError("QEMU console did not listen on 127.0.0.1:%d" % port)
    window = bytearray()
    sent = False
    sock.settimeout(.5)
    try:
        with path.open("wb") as out:
            while True:
                try:
                    data = sock.recv(65536)
                except socket.timeout:
                    continue
                if not data:
                    break
                out.write(data)
                out.flush()
                if not sent:
                    window.extend(data)
                    if len(window) > 8192:
                        del window[:-8192]
                    # NuttShell banner plus prompt avoids sending during boot
                    # or when the TCP server is an unrelated silent service.
                    if b"NuttShell (NSH) NuttX-D2X_TFT" in window and b"ap>" in window:
                        sock.sendall(COMMAND)
                        sent = True
                        print("rptun_autostart: guest NuttShell prompt; sent RPTUN start once", flush=True)
    finally:
        sock.close()
    return 0 if sent else 2


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--log", required=True)
    args = ap.parse_args(argv)
    if args.port < 1024 or args.port > 65535:
        ap.error("port must be 1024..65535")
    try:
        return run(args.port, args.log)
    except (OSError, RuntimeError) as exc:
        print("rptun_autostart: " + str(exc), file=sys.stderr, flush=True)
        return 1

if __name__ == "__main__":
    sys.exit(main())
