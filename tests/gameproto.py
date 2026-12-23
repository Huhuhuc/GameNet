"""场景服协议编解码（与 include/scene/protocol.hpp 对齐）。

帧格式：4 字节大端长度 + 正文；正文首字节为消息类型。
本模块只依赖标准库，供集成测试 / 压测 bot / 回放工具复用。
"""
import socket
import struct

MAX_PAYLOAD = 65536

# 消息类型
JOIN = 1
INPUT = 2
RESUME = 3
WELCOME = 10
SNAPSHOT = 11
FRAME = 12
DELTA = 13
ERROR = 14
PONG = 15

# 动作
ACTION_NONE = 0
ACTION_SKILL = 1
ACTION_RESPAWN = 2


def frame(body: bytes) -> bytes:
    return struct.pack("!I", len(body)) + body


def pack_join(name: str, room=0) -> bytes:
    b = name.encode()[:31]
    return frame(bytes([JOIN, len(b)]) + b + (struct.pack("<I", room) if room else b""))


def pack_input(seq, ms, dx, dy, action=ACTION_NONE, skill_id=0) -> bytes:
    body = struct.pack("<BIIbbBI", INPUT, seq & 0xFFFFFFFF, ms & 0xFFFFFFFF, dx, dy, action, skill_id)
    return frame(body)


def pack_pong(nonce: int) -> bytes:
    return frame(struct.pack("<BI", PONG, nonce))


def _unpack_entity(buf, off):
    eid, x, y, hp, mp, score = struct.unpack_from("<Q i i I I I", buf, off)
    return (eid, x, y, hp, mp, score), off + 28


def _entity_bytes(e):
    return struct.pack("<Q i i I I I", *e)


class Message:
    """解析后的消息。type 决定字段。"""

    def __init__(self, mtype, **kw):
        self.type = mtype
        self.__dict__.update(kw)

    def __repr__(self):
        fields = {k: v for k, v in vars(self).items() if k != "ticket"}
        return f"Message({self.type} {fields})"


def parse(body: bytes):
    if not body:
        return Message(-1)
    t = body[0]
    if t == WELCOME:
        eid, hz, w, h, r, seed = struct.unpack_from("<QIIIIQ", body, 1)
        length, ticket, last = struct.unpack_from("<B16sI", body, 33)
        if length != 16 or len(body) != 54:
            raise ValueError("unexpected WELCOME format")
        return Message(t, ticket=ticket, last_sequence=last, id=eid, tick_hz=hz, width=w, height=h, view_radius=r, seed=seed)
    if t == SNAPSHOT:
        tick, n = struct.unpack_from("<II", body, 1)
        off = 9
        ents = []
        for _ in range(n):
            e, off = _unpack_entity(body, off)
            ents.append(e)
        assert off == len(body), (off, len(body))
        return Message(t, tick=tick, entities=ents)
    if t == DELTA:
        tick, n = struct.unpack_from("<II", body, 1)
        off = 9
        enter = list(struct.unpack_from(f"<{n}Q", body, off)) if n else []
        off += 8 * n
        (n2,) = struct.unpack_from("<I", body, off)
        off += 4
        leave = list(struct.unpack_from(f"<{n2}Q", body, off)) if n2 else []
        off += 8 * n2
        (n3,) = struct.unpack_from("<I", body, off)
        off += 4
        upd = []
        for _ in range(n3):
            e, off = _unpack_entity(body, off)
            upd.append(e)
        seq, wait = struct.unpack_from("<II", body, off)
        off += 8
        return Message(t, tick=tick, enter=enter, leave=leave, upd=upd, ack_seq=seq, ack_wait_ms=wait)
    if t == FRAME:
        tick, n = struct.unpack_from("<II", body, 1)
        off = 9
        ents = []
        for _ in range(n):
            e, off = _unpack_entity(body, off)
            ents.append(e)
        seq, wait, stime = struct.unpack_from("<III", body, off)
        return Message(t, tick=tick, entities=ents, ack_seq=seq, ack_wait_ms=wait, server_time_ms=stime)
    if t == ERROR:
        code, = struct.unpack_from("<I", body, 1)
        ln = body[5]
        return Message(t, code=code, msg=body[6:6 + ln].decode(errors="replace"))
    if t == PONG:
        nonce, = struct.unpack_from("<I", body, 1)
        return Message(t, nonce=nonce)
    return Message(t)


class Client:
    """同步的帧客户端：connect() -> join() -> 循环 recv()。"""

    def __init__(self, addr, name="bot", timeout=5.0):
        self.addr = addr
        self.sock = socket.create_connection(addr, timeout=timeout)
        self.sock.settimeout(timeout)
        self.buf = bytearray()
        self.name = name
        self.id = 0
        self.tick_hz = 20
        self.width = 0
        self.height = 0
        self.radius = 0
        self.seed = 0

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send(self, data: bytes):
        self.sock.sendall(data)

    def join(self, name=None, room=0):
        n = name if name is not None else self.name
        self.send(pack_join(n, room))
        return self._welcome()

    def resume(self, player_id, ticket):
        self.send(frame(struct.pack("<BQB", RESUME, player_id, len(ticket)) + ticket))
        return self._welcome()

    def _welcome(self):
        msg = self.recv()  # WELCOME
        while msg.type != WELCOME:
            if msg.type == ERROR:
                raise RuntimeError(f"join rejected: {msg}")
            msg = self.recv()
        self.id = msg.id
        self.tick_hz = msg.tick_hz
        self.width = msg.width
        self.height = msg.height
        self.radius = msg.view_radius
        self.seed = msg.seed
        return msg

    def _next_frame(self):
        while True:
            if len(self.buf) >= 4:
                ln = struct.unpack_from("!I", self.buf, 0)[0]
                if ln > MAX_PAYLOAD:
                    raise RuntimeError("oversized frame from server")
                if len(self.buf) >= 4 + ln:
                    body = bytes(self.buf[4:4 + ln])
                    del self.buf[:4 + ln]
                    return parse(body)
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("connection closed")
            self.buf.extend(chunk)

    def recv(self, timeout=None):
        if timeout is not None:
            self.sock.settimeout(timeout)
        return self._next_frame()
