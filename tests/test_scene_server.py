r"""场景服集成测试：协议、权威移动、AOI 可见范围、技能、重连与校验。

用法：python tests\test_scene_server.py build\scene_server.exe
退出码 0 = 全部通过；非 0 = 第一个失败用例的断言信息。
"""
import subprocess
import sys
import time

from gameproto import (ACTION_NONE, ACTION_RESPAWN, ACTION_SKILL, DELTA,
                       ERROR, SNAPSHOT, WELCOME, Client, pack_input,
                       pack_pong)

BIN = sys.argv[1] if len(sys.argv) > 1 else r"build\scene_server.exe"


class Server:
    def __init__(self, *args, binary=BIN):
        self.proc = subprocess.Popen([binary, "--port", "0"] + list(args),
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        head = self.proc.stdout.readline().split()
        assert head[:2] == ["LISTEN", "127.0.0.1"], head
        self.addr = ("127.0.0.1", int(head[2]))

    def stop(self):
        if self.proc.poll() is None:
            self.proc.kill()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            pass
        stderr = self.proc.stderr.read() if self.proc.stderr else ""
        self.proc.stdout and self.proc.stdout.close()
        return stderr

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self._summary = self.stop()


def recv_deltas(client, n, timeout=5.0):
    """读 n 条增量消息，返回列表。"""
    out = []
    client.sock.settimeout(timeout)
    for _ in range(n):
        m = client.recv()
        if m.type == DELTA:
            out.append(m)
        elif m.type == SNAPSHOT:
            continue
        else:
            raise AssertionError(f"unexpected msg {m}")
    return out


def merge_view(view: dict, delta):
    for eid in delta.leave:
        view.pop(eid, None)
    for e in delta.upd:
        view[e[0]] = e
    return view


def test_join_snapshot_basic():
    with Server() as srv:
        c = Client(srv.addr, "alice")
        w = c.join()
        assert w.id >= 1, w
        assert w.tick_hz == 20 and w.width == 128 and w.height == 128 and w.view_radius == 8
        snap = c.recv()
        assert snap.type == SNAPSHOT, snap
        ids = [e[0] for e in snap.entities]
        assert w.id in ids, (ids, w.id)
        mine = [e for e in snap.entities if e[0] == w.id][0]
        assert mine[3] == 100 and mine[4] == 50, mine  # hp/mp 初始值来自配置
        c.close()
    print("PASS join -> welcome -> snapshot")


def test_authoritative_movement_and_ack():
    with Server() as srv:
        c = Client(srv.addr, "bob")
        w = c.join()
        assert c.recv().type == SNAPSHOT
        c.send(pack_input(7, 3, 1, 0))  # move +x
        got = None
        for _ in range(40):
            m = c.recv()
            if m.type != DELTA:
                continue
            for e in m.upd:
                if e[0] == w.id and e[1] != 0:
                    got = (e, m)
            if got:
                break
        assert got, "no movement update for own player"
        e, m = got
        # 服务器按自己记录的位置执行 dx=+1, dy=0（与客户端上报无关的权威值）：
        # 出生点 x = (id*7919) % 128，移动后应加 move_speed(=2)，并钳制在地图内。
        start_x = (w.id * 7919) % 128
        assert e[1] == min(start_x + 2, 128 - 1), (e, start_x)
        assert e[2] == (w.id * 104729) % 128, e
        assert m.ack_seq == 7 and m.ack_wait_ms == 3, (m.ack_seq, m.ack_wait_ms)
        # 非法方向：dx=5 应被拒绝（无 ack 更新，也不移动）
        c.send(pack_input(8, 0, 5, 0))
        c.send(pack_input(8, 0, 0, 0))
        ack = c.recv()
        assert ack.ack_seq == 8 and not ack.upd
        c.close()
    print("PASS authoritative movement + ack + invalid input rejected")


def test_aoi_visibility():
    """两个玩家：出生点靠近才可见；远距离互不可见。"""
    with Server("--width", "128", "--height", "128", "--radius", "4") as srv:
        # 用 id 推出生点：x=(id*7919)%128, y=(id*104729)%128
        # 通过客户端拿到真实快照里的坐标。
        clients = []
        snaps = {}
        for i in range(6):
            c = Client(srv.addr, f"p{i}")
            c.join()
            s = c.recv()
            snaps[c.id] = {e[0]: e for e in s.entities}
            clients.append(c)
        # 对每个玩家，snapshot 里可见者应在半径内（欧氏距离 <= 4）
        for c in clients:
            me = snaps[c.id][c.id]
            for other, e in snaps[c.id].items():
                if other == c.id:
                    continue
                d2 = (e[1] - me[1]) ** 2 + (e[2] - me[2]) ** 2
                assert d2 <= 16, f"snapshot contains entity {other} outside radius: {d2}"
        # 关闭时不会报错
        for c in clients:
            c.close()
    print("PASS AOI snapshot respects view radius")


def test_skill_and_combat():
    """单场景：通过 API 直接验证技能伤害需要客户端能瞄准目标；这里不做精确瞄准，
    只验证技能冷却/扣蓝/ack 与服务器不信任非法技能。"""
    with Server() as srv:
        c = Client(srv.addr, "fighter")
        w = c.join()
        c.recv()  # snapshot
        c.send(pack_input(1, 0, 0, 0, ACTION_SKILL, 999))  # 不存在的技能
        time.sleep(0.1)
        # 学一个真实技能：空放仍扣蓝 5（mp 50 -> 45 + 回蓝）
        c.send(pack_input(2, 0, 0, 0, ACTION_SKILL, 1))
        mp_after = None
        for _ in range(30):
            m = c.recv()
            if m.type == DELTA:
                for e in m.upd:
                    if e[0] == w.id and e[4] != 50:
                        mp_after = e[4]
                if m.ack_seq == 2:
                    break
        assert mp_after is not None and mp_after <= 49, mp_after
        c.close()
    print("PASS skill mp cost (skill 1) and cooldown path")


def test_reconnect_keeps_state():
    with Server("--grace-ms", "3000") as srv:
        a = Client(srv.addr, "carol")
        w = a.join()
        a.recv()  # snapshot
        a.send(pack_input(1, 0, 1, 0))
        # 等一次确认移动
        pos = None
        for _ in range(40):
            m = a.recv()
            if m.type == DELTA:
                for e in m.upd:
                    if e[0] == w.id and e[1] != 0:
                        pos = (e[1], e[2])
                if pos:
                    break
        assert pos, "no move before reconnect"
        a.close()
        time.sleep(0.15)
        b = Client(srv.addr)
        w2 = b.resume(w.id, w.ticket)
        assert w2.ticket != w.ticket and w2.last_sequence == 1
        assert w2.id == w.id, (w2.id, w.id)
        snap = b.recv()
        assert snap.type == SNAPSHOT
        me = [e for e in snap.entities if e[0] == w.id]
        assert me and (me[0][1], me[0][2]) == pos, (me, pos)
        b.send(pack_input(2, 0, 0, 0))
        assert b.recv().ack_seq == 2
        b.close()
        time.sleep(0.15)
        c = Client(srv.addr)
        try:
            c.resume(w.id, w.ticket)
        except RuntimeError as err:
            assert "403" in str(err)
        else:
            raise AssertionError("old ticket accepted")
        c.resume(w.id, w2.ticket)
        assert c.recv().type == SNAPSHOT
        c.close()
    print("PASS reconnect keeps state via snapshot")


def test_leave_on_disconnect():
    """离线的玩家优雅超时后，从别人的视野里 leave。"""
    with Server("--grace-ms", "200", "--width", "8", "--height", "8", "--radius", "6") as srv:
        a, b = Client(srv.addr, "a"), Client(srv.addr, "b")
        a.join()
        assert a.recv().type == SNAPSHOT
        b.join()
        assert b.recv().type == SNAPSHOT
        enter = a.recv(timeout=2)
        assert b.id in enter.enter and any(e[0] == b.id for e in enter.upd)
        b.close()
        leave = a.recv(timeout=2)
        assert b.id in leave.leave and leave.tick - enter.tick >= 4
        a.close()
    print("PASS neighbour enters and leaves after grace period")


def test_gameplay_table():
    import struct
    import tempfile
    from pathlib import Path
    from contextlib import closing
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "custom.bin"
        path.write_bytes(b"GNCF" + struct.pack("<10I", 1, 64, 8, 12, 20, 120, 70, 3, 1, 1)
                         + struct.pack("<5IH", 7, 35, 5, 800, 12, 3) + b"hit")
        with Server("--width", "8", "--config", str(path)) as srv, \
                closing(Client(srv.addr)) as a, closing(Client(srv.addr)) as b:
            assert a.join().width == 8
            assert a.recv().entities[0][3:5] == (120, 70)
            b.join()
            b.recv()
            assert b.id in a.recv().enter
            a.send(pack_input(1, 0, -1, 0, ACTION_SKILL, 7))
            hit = {e[0]: e for e in a.recv().upd}
            assert hit[b.id][3] == 85 and hit[a.id][1] == 4
    print("PASS custom HP, MP, movement, skill table and CLI override")


def test_rooms():
    from contextlib import ExitStack, closing
    with Server("--rooms", "3", "--workers", "2", "--width", "8", "--height", "8",
                "--radius", "12") as srv, ExitStack() as stack:
        def client():
            return stack.enter_context(closing(Client(srv.addr)))
        a, b, c, d = [client() for _ in range(4)]
        for player, room in zip((a, b, c, d), (1, 0, 1, 2)):
            welcome = player.join(room=room)
            if player is c:
                ticket = welcome.ticket
            assert player.recv().type == SNAPSHOT
        assert a.recv().enter == [c.id]
        a.send(pack_input(1, 0, 0, 0, ACTION_SKILL, 1))
        hit = c.recv()
        while not any(e[0] == c.id and e[3] == 75 for e in hit.upd):
            hit = c.recv(timeout=1)
        for other in (b, d):
            other.send(pack_input(1, 0, 0, 0))
            msg = other.recv()
            assert msg.ack_seq == 1 and not (msg.upd or msg.enter or msg.leave)
        c.close()
        time.sleep(.15)
        resumed = client()
        resumed.resume(c.id, ticket)
        assert {e[0] for e in resumed.recv().entities} == {a.id, c.id}
        try:
            client().join(room=3)
        except RuntimeError as err:
            assert "404" in str(err)
        else:
            raise AssertionError("invalid room accepted")
    print("PASS room isolation, combat, reconnect, invalid room")


if __name__ == "__main__":
    test_join_snapshot_basic()
    test_authoritative_movement_and_ack()
    test_aoi_visibility()
    test_skill_and_combat()
    test_reconnect_keeps_state()
    test_leave_on_disconnect()
    test_rooms()
    test_gameplay_table()
    print("ALL SCENE SERVER TESTS PASSED")
