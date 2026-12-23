#!/usr/bin/env python3
"""Interactive TLV terminal client for the local Android AOA bridge."""

import os
import select
import signal
import socket
import struct
import sys
import termios
import time
import tty

HOST = "127.0.0.1"
PORT = 19119
MAX_FRAME = 65536
DATA = 0x01
RESIZE = 0x02
PING = 0x03
PONG = 0x04


def encode_frame(kind, payload=b""):
    if len(payload) > MAX_FRAME:
        raise ValueError("TLV payload exceeds 65536 bytes")
    return struct.pack("!BI", kind, len(payload)) + payload


def get_terminal_size():
    try:
        import shutil

        size = shutil.get_terminal_size()
        return max(1, min(size.columns, 65535)), max(1, min(size.lines, 65535))
    except (OSError, ValueError):
        return 80, 24


def write_all(fd, data):
    view = memoryview(data)
    while view:
        written = os.write(fd, view)
        view = view[written:]


def run():
    sock = socket.create_connection((HOST, PORT))
    sock.setblocking(False)
    stdin_fd = sys.stdin.fileno()
    stdout_fd = sys.stdout.fileno()
    old_termios = None
    if sys.stdin.isatty():
        old_termios = termios.tcgetattr(stdin_fd)
        tty.setraw(stdin_fd)

    resize_pending = True
    previous_winch = signal.getsignal(signal.SIGWINCH)

    def on_winch(_signum, _frame):
        nonlocal resize_pending
        resize_pending = True

    incoming = bytearray()
    outgoing = bytearray()
    next_ping = time.monotonic() + 5.0
    try:
        signal.signal(signal.SIGWINCH, on_winch)
        while True:
            now = time.monotonic()
            if resize_pending:
                cols, rows = get_terminal_size()
                outgoing.extend(
                    encode_frame(RESIZE, struct.pack("!HH", cols, rows))
                )
                resize_pending = False
            if now >= next_ping:
                outgoing.extend(encode_frame(PING))
                next_ping = now + 5.0

            readable, writable, _ = select.select(
                [sock, stdin_fd],
                [sock] if outgoing else [],
                [],
                max(0.0, min(0.5, next_ping - now)),
            )
            for source in readable:
                if source is sock:
                    try:
                        chunk = sock.recv(16384)
                    except BlockingIOError:
                        continue
                    if not chunk:
                        return
                    incoming.extend(chunk)
                    offset = 0
                    while len(incoming) - offset >= 5:
                        kind, length = struct.unpack_from("!BI", incoming, offset)
                        if length > MAX_FRAME:
                            raise ValueError("server sent an oversized TLV frame")
                        end = offset + 5 + length
                        if len(incoming) < end:
                            break
                        payload = incoming[offset + 5 : end]
                        if kind == DATA:
                            write_all(stdout_fd, payload)
                        elif kind != PONG:
                            raise ValueError("server sent unsupported TLV type")
                        offset = end
                    if offset:
                        del incoming[:offset]
                else:
                    data = os.read(stdin_fd, 16384)
                    if not data:
                        return
                    outgoing.extend(encode_frame(DATA, data))
            if sock in writable and outgoing:
                try:
                    sent = sock.send(outgoing)
                except BlockingIOError:
                    continue
                del outgoing[:sent]
    finally:
        signal.signal(signal.SIGWINCH, previous_winch)
        if old_termios is not None:
            termios.tcsetattr(stdin_fd, termios.TCSADRAIN, old_termios)
        sock.close()


if __name__ == "__main__":
    try:
        run()
    except (OSError, ValueError) as error:
        print("nbt_term_client:", error, file=sys.stderr)
        sys.exit(1)
