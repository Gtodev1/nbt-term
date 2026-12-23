#!/usr/bin/env python3

import fcntl
import os
import select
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


def frame(message_type, payload=b""):
    if len(payload) > MAX_FRAME:
        raise ValueError("frame payload too large")
    return bytes([message_type]) + struct.pack(">I", len(payload)) + payload


def set_winsize(fd, cols, rows):
    fcntl.ioctl(fd, termios.TIOCSWINSZ,
                struct.pack("HHHH", rows, cols, 0, 0))


def spawn_shell():
    master, slave = os.openpty()
    pid = os.fork()
    if pid == 0:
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
    os.close(slave)
    set_winsize(master, 80, 24)
    return pid, master


def recv_exact_frames(stream, conn):
    closed = False
    while len(stream) >= 5:
        message_type = stream[0]
        length = struct.unpack(">I", stream[1:5])[0]
        if length > MAX_FRAME:
            raise ValueError("incoming frame payload exceeds 65536 bytes")
        if len(stream) < 5 + length:
            break
        payload = bytes(stream[5:5 + length])
        del stream[:5 + length]
        if message_type == DATA:
            yield "data", payload
        elif message_type == RESIZE:
            if len(payload) != 4:
                raise ValueError("resize frame payload must be exactly 4 bytes")
            cols, rows = struct.unpack(">HH", payload)
            yield "resize", (cols, rows)
        elif message_type == PING:
            conn.sendall(frame(PONG, payload))
        elif message_type == PONG:
            pass

    return closed


def main():
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind((HOST, PORT))
    listener.listen(1)
    print("Mock server listening on 127.0.0.1:19119")

    conn, _ = listener.accept()
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    listener.close()
    pid, master = spawn_shell()
    stream = bytearray()

    try:
        while True:
            readable, _, _ = select.select([conn, master], [], [])
            if conn in readable:
                chunk = conn.recv(65536)
                if not chunk:
                    break
                stream.extend(chunk)
                for action, value in recv_exact_frames(stream, conn):
                    if action == "data":
                        os.write(master, value)
                    elif action == "resize":
                        set_winsize(master, value[0], value[1])
            if master in readable:
                try:
                    output = os.read(master, 4096)
                except OSError:
                    break
                if not output:
                    break
                conn.sendall(frame(DATA, output))
    finally:
        conn.close()
        os.close(master)
        try:
            os.kill(pid, 15)
            os.waitpid(pid, 0)
        except (ProcessLookupError, ChildProcessError):
            pass


if __name__ == "__main__":
    main()
