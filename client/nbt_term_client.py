#!/usr/bin/env python3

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


def frame(message_type, payload=b""):
    if len(payload) > MAX_FRAME:
        raise ValueError("frame payload too large")
    return bytes([message_type]) + struct.pack(">I", len(payload)) + payload


def terminal_size():
    try:
        size = os.get_terminal_size(sys.stdin.fileno())
        return size.columns, size.lines
    except (AttributeError, OSError):
        return 80, 24


def send_resize(sock):
    cols, rows = terminal_size()
    sock.sendall(frame(RESIZE, struct.pack(">HH", cols, rows)))


def main():
    sock = socket.create_connection((HOST, PORT), timeout=5)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    stdin_fd = sys.stdin.fileno()
    old_term = termios.tcgetattr(stdin_fd)
    tty.setraw(stdin_fd)
    resize_pending = True
    stream = bytearray()
    last_ping = time.monotonic()

    def on_winch(_signum, _frame):
        nonlocal resize_pending
        resize_pending = True

    old_winch = signal.signal(signal.SIGWINCH, on_winch)

    try:
        send_resize(sock)
        while True:
            now = time.monotonic()
            if now - last_ping >= 5:
                sock.sendall(frame(PING))
                last_ping = now

            timeout = max(0.05, min(5.0 - (now - last_ping), 1.0))
            readable, _, _ = select.select([sock, sys.stdin], [], [], timeout)

            if resize_pending:
                send_resize(sock)
                resize_pending = False

            if sock in readable:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                stream.extend(chunk)
                while len(stream) >= 5:
                    message_type = stream[0]
                    length = struct.unpack(">I", stream[1:5])[0]
                    if length > MAX_FRAME:
                        raise ValueError("remote frame payload exceeds 65536 bytes")
                    if len(stream) < 5 + length:
                        break
                    payload = bytes(stream[5:5 + length])
                    del stream[:5 + length]
                    if message_type == DATA:
                        sys.stdout.buffer.write(payload)
                        sys.stdout.buffer.flush()
                    elif message_type == PONG:
                        pass

            if sys.stdin in readable:
                data = os.read(stdin_fd, 16384)
                if not data:
                    break
                sock.sendall(frame(DATA, data))
    finally:
        signal.signal(signal.SIGWINCH, old_winch)
        termios.tcsetattr(stdin_fd, termios.TCSADRAIN, old_term)
        sock.close()


if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, ConnectionError, socket.timeout, OSError, ValueError) as exc:
        print("\r\nnbt-term client: {}".format(exc), file=sys.stderr)
        sys.exit(1)
