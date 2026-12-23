#!/usr/bin/env python3
"""Loopback TLV server backed by a local interactive /bin/sh PTY."""

import fcntl
import os
import pty
import select
import signal
import socket
import struct
import termios

HOST = "127.0.0.1"
PORT = 19119
MAX_FRAME = 65536
DATA = 0x01
RESIZE = 0x02
PING = 0x03
PONG = 0x04


def frame(kind, payload=b""):
    return struct.pack("!BI", kind, len(payload)) + payload


def set_winsize(master, cols, rows):
    fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))


def serve(connection):
    master, slave = pty.openpty()
    pid = os.fork()
    if pid == 0:
        try:
            connection.close()
            os.close(master)
            os.setsid()
            fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
            os.dup2(slave, 0)
            os.dup2(slave, 1)
            os.dup2(slave, 2)
            if slave > 2:
                os.close(slave)
            os.environ["TERM"] = "xterm-256color"
            os.execl("/bin/sh", "sh", "-i")
        finally:
            os._exit(127)

    os.close(slave)
    connection.setblocking(False)
    buffered = bytearray()
    outgoing = bytearray()
    child_reaped = False
    try:
        while True:
            readable, writable, _ = select.select(
                [connection, master], [connection] if outgoing else [], [], 0.2
            )
            if connection in readable:
                data = connection.recv(16384)
                if not data:
                    break
                buffered.extend(data)
                offset = 0
                while len(buffered) - offset >= 5:
                    kind, length = struct.unpack_from("!BI", buffered, offset)
                    if length > MAX_FRAME:
                        raise ValueError("client sent an oversized TLV frame")
                    end = offset + 5 + length
                    if len(buffered) < end:
                        break
                    payload = bytes(buffered[offset + 5 : end])
                    if kind == DATA:
                        view = memoryview(payload)
                        while view:
                            written = os.write(master, view)
                            view = view[written:]
                    elif kind == RESIZE:
                        if len(payload) != 4:
                            raise ValueError("RESIZE payload must contain 4 bytes")
                        cols, rows = struct.unpack("!HH", payload)
                        set_winsize(master, cols, rows)
                    elif kind == PING:
                        outgoing.extend(frame(PONG, payload))
                    else:
                        raise ValueError("unsupported TLV type")
                    offset = end
                if offset:
                    del buffered[:offset]

            if master in readable:
                try:
                    data = os.read(master, 4096)
                except OSError:
                    break
                if not data:
                    break
                outgoing.extend(frame(DATA, data))

            if connection in writable and outgoing:
                sent = connection.send(outgoing)
                del outgoing[:sent]

            result, _ = os.waitpid(pid, os.WNOHANG)
            if result == pid:
                child_reaped = True
                break
    finally:
        connection.close()
        os.close(master)
        if not child_reaped:
            try:
                os.kill(pid, signal.SIGHUP)
            except ProcessLookupError:
                pass
            try:
                os.waitpid(pid, 0)
            except ChildProcessError:
                pass


def main():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((HOST, PORT))
        server.listen(1)
        print("mock shell listening on {}:{}".format(HOST, PORT), flush=True)
        connection, address = server.accept()
        print("client connected from {}".format(address), flush=True)
        serve(connection)


if __name__ == "__main__":
    main()
