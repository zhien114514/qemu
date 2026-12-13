#!/usr/bin/env python3
"""Loopback-only QEMU NSH UART bridge (stdlib only).

QEMU serial0: -serial tcp:127.0.0.1:4601,server=on,wait=off
Run: python nsh_console.py --port 4601 --log console.log --control-port 4605

Control clients send UTF-8 LF or CRLF terminated lines, at most 4096 bytes
excluding the terminator. NUL, embedded CR and invalid UTF-8 are rejected by
closing that client, without forwarding the offending line. Valid lines are
sent to the guest with CRLF; there is no host shell or physical serial access.
Clients receive only live raw UART bytes after connecting (no log replay and
no protocol responses). The append-only binary log may independently be tailed.

Commands received while UART is disconnected are discarded. On disconnect,
unsent data is discarded too: delivery is best-effort, never automatically
replayed, and a partially sent command cannot be recalled. Slow control readers
are disconnected to bound memory; a bounded logging queue applies backpressure
to UART reads. A dedicated writer prevents disk I/O blocking the selector loop.
"""
from __future__ import annotations

import argparse
import errno
import queue
import selectors
import socket
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

HOST = "127.0.0.1"
MAX_LINE = 4096
MAX_PENDING = 1024 * 1024


@dataclass
class _Client:
    sock: socket.socket
    incoming: bytearray = field(default_factory=bytearray)
    outgoing: bytearray = field(default_factory=bytearray)


class ConsoleBridge:
    """Single-use bridge; call stop() from another thread for clean shutdown."""

    def __init__(self, port: int, log: str | Path, control_port: int = 4605,
                 retry_delay: float = 0.25):
        if not 1 <= port <= 65535 or not 0 <= control_port <= 65535:
            raise ValueError("ports must be valid TCP ports (control port 0 selects a free port)")
        self.port = port
        self.log_path = Path(log)
        self.control_port = control_port
        self.retry_delay = retry_delay
        self.ready = threading.Event()
        self.connected = threading.Event()
        self._stop = threading.Event()
        self._log_stop = threading.Event()
        self._logs: queue.Queue[bytes] = queue.Queue(maxsize=256)
        self._log_error: BaseException | None = None
        self._selector = selectors.DefaultSelector()
        self._clients: dict[socket.socket, _Client] = {}
        self._uart: socket.socket | None = None
        self._connecting = False
        self._pending = bytearray()
        self._next_retry = 0.0

    def stop(self):
        self._stop.set()

    def _close_socket(self, sock):
        try:
            self._selector.unregister(sock)
        except (KeyError, ValueError):
            pass
        sock.close()

    def _drop_client(self, client):
        self._clients.pop(client.sock, None)
        self._close_socket(client.sock)

    def _drop_uart(self):
        if self._uart is not None:
            self._close_socket(self._uart)
        self._uart = None
        self._connecting = False
        self.connected.clear()
        self._pending.clear()  # Never replay submitted commands after reconnect.
        self._next_retry = time.monotonic() + self.retry_delay

    def _connect(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.setblocking(False)
        result = sock.connect_ex((HOST, self.port))
        pending = {0, errno.EINPROGRESS, errno.EWOULDBLOCK, errno.EALREADY,
                   getattr(errno, "WSAEWOULDBLOCK", 10035)}
        if result not in pending:
            sock.close()
            self._next_retry = time.monotonic() + self.retry_delay
            return
        self._uart = sock
        self._connecting = result != 0
        if not self._connecting:
            self.connected.set()
        self._selector.register(sock, selectors.EVENT_READ | selectors.EVENT_WRITE, "uart")

    def _uart_interest(self):
        if self._uart is None:
            return
        events = 0 if self._logs.full() else selectors.EVENT_READ
        if self._connecting or self._pending:
            events |= selectors.EVENT_WRITE
        try:
            self._selector.get_key(self._uart)
        except KeyError:
            if events:
                self._selector.register(self._uart, events, "uart")
        else:
            if events:
                self._selector.modify(self._uart, events, "uart")
            else:
                self._selector.unregister(self._uart)

    def _client_interest(self, client):
        self._selector.modify(client.sock, selectors.EVENT_READ |
                              (selectors.EVENT_WRITE if client.outgoing else 0), client)

    def _read_commands(self, client):
        data = client.sock.recv(8192)
        if not data:
            self._drop_client(client)
            return
        client.incoming.extend(data)
        while True:
            end = client.incoming.find(b"\n")
            if end < 0:
                # Permit one trailing CR in addition to the maximum payload.
                if (len(client.incoming) > MAX_LINE + 1 or
                    (len(client.incoming) == MAX_LINE + 1 and client.incoming[-1] != 13) or
                    b"\x00" in client.incoming):
                    self._drop_client(client)
                return
            line = bytes(client.incoming[:end])
            del client.incoming[:end + 1]
            if line.endswith(b"\r"):
                line = line[:-1]
            try:
                line.decode("utf-8", errors="strict")
                if len(line) > MAX_LINE or b"\x00" in line or b"\r" in line:
                    raise ValueError("invalid command line")
            except (UnicodeDecodeError, ValueError):
                self._drop_client(client)
                return
            if self.connected.is_set():
                if len(self._pending) + len(line) + 2 > MAX_PENDING:
                    self._drop_client(client)
                    return
                self._pending.extend(line + b"\r\n")

    def _uart_io(self, mask):
        sock = self._uart
        if self._connecting:
            if sock.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR):
                self._drop_uart()
                return
            self._connecting = False
            self.connected.set()
        if mask & selectors.EVENT_READ and not self._logs.full():
            try:
                data = sock.recv(65536)
            except BlockingIOError:
                data = None
            if data == b"":
                self._drop_uart()
                return
            if data:
                self._logs.put_nowait(data)
                for client in list(self._clients.values()):
                    if len(client.outgoing) + len(data) > MAX_PENDING:
                        self._drop_client(client)
                    else:
                        client.outgoing.extend(data)
                        self._client_interest(client)
        if mask & selectors.EVENT_WRITE and self._pending:
            try:
                sent = sock.send(self._pending)
                del self._pending[:sent]
            except BlockingIOError:
                pass

    def _write_log(self, stream):
        try:
            while not self._log_stop.is_set() or not self._logs.empty():
                try:
                    data = self._logs.get(timeout=0.05)
                except queue.Empty:
                    continue
                view = memoryview(data)
                while view:
                    written = stream.write(view)
                    if not written:
                        raise OSError("short log write")
                    view = view[written:]
        except BaseException as exc:
            self._log_error = exc
            self._stop.set()

    def serve_forever(self):
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        writer = None
        stream = None
        try:
            # In particular, do NOT use SO_REUSEADDR on Windows: occupied control
            # ports must fail rather than permitting a second listener to bind.
            if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
                listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            listener.bind((HOST, self.control_port))
            listener.listen(16)
            listener.setblocking(False)
            self.control_port = listener.getsockname()[1]
            stream = self.log_path.open("ab", buffering=0)
            writer = threading.Thread(target=self._write_log, args=(stream,),
                                      name="nsh-log-writer", daemon=True)
            writer.start()
            self._selector.register(listener, selectors.EVENT_READ, "listener")
            self.ready.set()
            while not self._stop.is_set():
                if self._uart is None and time.monotonic() >= self._next_retry:
                    self._connect()
                self._uart_interest()
                for key, mask in self._selector.select(timeout=0.05):
                    if key.data == "listener":
                        try:
                            sock, _ = listener.accept()
                        except BlockingIOError:
                            continue
                        sock.setblocking(False)
                        client = _Client(sock)
                        self._clients[sock] = client
                        self._selector.register(sock, selectors.EVENT_READ, client)
                    elif key.data == "uart":
                        try:
                            self._uart_io(mask)
                        except OSError:
                            self._drop_uart()
                    else:
                        client = key.data
                        try:
                            if mask & selectors.EVENT_READ:
                                self._read_commands(client)
                            if client.sock in self._clients and mask & selectors.EVENT_WRITE:
                                try:
                                    sent = client.sock.send(client.outgoing)
                                    del client.outgoing[:sent]
                                except BlockingIOError:
                                    pass
                            if client.sock in self._clients:
                                self._client_interest(client)
                        except BlockingIOError:
                            pass
                        except OSError:
                            self._drop_client(client)
        finally:
            for client in list(self._clients.values()):
                self._drop_client(client)
            self._drop_uart()
            self._close_socket(listener)
            self._selector.close()
            self._log_stop.set()
            if writer is not None:
                writer.join()
            if stream is not None:
                stream.close()
        if self._log_error is not None:
            raise OSError(f"UART log write failed: {self._log_error}") from self._log_error


def _port(value):
    result = int(value)
    if not 1 <= result <= 65535:
        raise argparse.ArgumentTypeError("port must be between 1 and 65535")
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=_port, default=4601, help="QEMU UART TCP port (default: 4601)")
    parser.add_argument("--log", required=True, help="append-only raw UART log file")
    parser.add_argument("--control-port", type=_port, default=4605,
                        help="loopback control TCP port (default: 4605)")
    args = parser.parse_args(argv)
    bridge = ConsoleBridge(args.port, args.log, args.control_port)
    try:
        bridge.serve_forever()
    except KeyboardInterrupt:
        return 0
    except OSError as exc:
        print(f"nsh_console: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
