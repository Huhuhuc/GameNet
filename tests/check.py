import socket
import struct
import sys
import subprocess
import time
from contextlib import contextmanager, ExitStack


@contextmanager
def server(binary, idle=60):
    proc = subprocess.Popen([binary, "0", str(idle)], stdout=subprocess.PIPE, text=True)
    try:
        line = proc.stdout.readline().split()
        assert line[:2] == ["LISTEN", "127.0.0.1"], line
        yield ("127.0.0.1", int(line[2]))
    finally:
        if proc.poll() is None:
            proc.terminate()
        proc.wait(timeout=3)
        proc.stdout.close()


def frame(body):
    return struct.pack("!I", len(body)) + body


def verify(sock, expected):
    buf = bytearray()
    while len(buf) < len(expected):
        chunk = sock.recv(len(expected) - len(buf))
        if not chunk:
            raise EOFError(len(buf))
        buf.extend(chunk)
    if buf != expected:
        raise ValueError("echo mismatch")


def check(addr):
    def connect():
        return socket.create_connection(addr, timeout=4)

    with connect() as s:
        msg = frame(b"hello\x00!")
        for part in (msg[:2], msg[2:6], msg[6:]):
            s.sendall(part)
            time.sleep(.02)
        verify(s, msg)
        batch = frame(b"") + frame(b"abc") + frame(bytes(range(256)) * 256)
        s.sendall(batch)
        s.shutdown(socket.SHUT_WR)
        verify(s, batch)
        assert s.recv(1) == b""
    print("PASS fragmented frame, coalesced frames, empty, 64 KiB, half-close")
    with connect() as s:
        s.sendall(struct.pack("!I", 65537))
        try:
            assert s.recv(1) == b""
        except ConnectionResetError:
            pass
    with connect() as s:
        s.sendall(frame(b"partial")[:-2])
    print("PASS oversized frame and truncated connection")
    with ExitStack() as stack:
        sockets = [stack.enter_context(connect()) for _ in range(64)]
        for i, s in enumerate(sockets):
            s.sendall(frame(bytes([i])) * 100)
        for i, s in enumerate(sockets):
            verify(s, frame(bytes([i])) * 100)
    print("PASS 64 simultaneous connections, 6400 replies")
    with connect() as s:
        assert s.recv(1) == b""
    print("PASS idle timeout")


if __name__ == "__main__":
    with server(sys.argv[1], 2) as addr:
        check(addr)
