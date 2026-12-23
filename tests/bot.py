"""压测 bot：N 个客户端连上场景服，持续发送移动/技能输入并校验下行增量。

用法：
    python tests/bot.py [scene_server.exe] [--clients 100] [--seconds 10]
                        [--tick-hz 20] [--width 128 --height 128] [--radius 8]
                        [--aoi grid] [--seed 42] [--csv out.csv]

按序号匹配输入与确认，统计客户端单调时钟往返时间。每批仅采样最新确认。
"""
import argparse
import csv
import random
import os
import math
import socket
import subprocess
import sys
import threading
import time

from gameproto import (ACTION_SKILL, ACTION_RESPAWN, DELTA, SNAPSHOT, Client,
                       pack_input)

BIN_DEFAULT = r"build\scene_server.exe"


class Bot(threading.Thread):
    def __init__(self, addr, idx, opts, barrier, results):
        super().__init__(daemon=True)
        self.addr = addr
        self.idx = idx
        self.opts = opts
        self.barrier = barrier
        self.results = results
        self.rng = random.Random(opts.seed * 1000003 + idx)
        self.acks = []
        self.sent = 0
        self.recv = 0

    def run(self):
        try:
            self.client = Client(self.addr, f"bot{self.idx}", timeout=10.0)
            self.client.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.client.join(room=self.idx % self.opts.rooms)
            snap = self.client.recv()
            if snap.type != SNAPSHOT:
                raise RuntimeError("expected snapshot")
            self.barrier.wait(timeout=20)
            seq = 1
            next_send = time.perf_counter()
            deadline = next_send + self.opts.seconds
            pending = {}
            last_tick = snap.tick
            alive = True
            while True:
                now = time.perf_counter()
                if now >= deadline and (not pending or now >= deadline + 0.5):
                    break
                if now < deadline and now >= next_send:
                    dx = self.rng.choice([-1, 0, 0, 1])
                    dy = self.rng.choice([-1, 0, 0, 1])
                    act = ACTION_SKILL if self.rng.random() < 0.05 else 0
                    if not alive:
                        act, dx, dy = ACTION_RESPAWN, 0, 0
                    packet = pack_input(seq, 0, dx, dy, act, int(act == ACTION_SKILL))
                    pending[seq] = time.perf_counter()
                    self.client.send(packet)
                    self.sent += 1
                    seq += 1
                    next_send += 0.1
                    if next_send <= now:
                        next_send = now + 0.1
                wake = min(next_send, deadline) if now < deadline else deadline + 0.5
                try:
                    m = self.client.recv(timeout=max(.001, wake - time.perf_counter()))
                except socket.timeout:
                    continue
                received = time.perf_counter()
                if m.type != DELTA or m.tick <= last_tick:
                    raise RuntimeError("unexpected message or non-increasing tick")
                self.recv += 1
                last_tick = m.tick
                for entity in m.upd:
                    if entity[0] == self.client.id:
                        alive = entity[3] > 0
                if m.ack_seq:
                    if m.ack_seq not in pending:
                        raise RuntimeError("unknown or repeated ACK")
                    self.acks.append((received - pending[m.ack_seq]) * 1000)
                    pending = {k: v for k, v in pending.items() if k > m.ack_seq}
            if self.sent and not self.acks:
                raise RuntimeError("no ACK samples")
        except Exception as e:
            self.results["errors"].append(f"bot{self.idx}: {e!r}")
            self.barrier.abort()
        finally:
            if hasattr(self, "client"):
                self.client.close()


def percentile(sorted_vals, p):
    if not sorted_vals:
        return 0
    return round(sorted_vals[math.ceil(len(sorted_vals) * p / 100) - 1], 3)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary", nargs="?", default=BIN_DEFAULT)
    ap.add_argument("--monsters", type=int, default=0)
    ap.add_argument("--record")
    ap.add_argument("--rooms", type=int, default=1)
    ap.add_argument("--workers", type=int, default=1)
    ap.add_argument("--clients", type=int, default=100)
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--tick-hz", type=int, default=20)
    ap.add_argument("--width", type=int, default=128)
    ap.add_argument("--height", type=int, default=128)
    ap.add_argument("--radius", type=int, default=8)
    ap.add_argument("--aoi", default="grid")
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--csv", default="")
    opt = ap.parse_args()

    proc = subprocess.Popen([opt.binary, "--port", "0", "--tick-hz", str(opt.tick_hz),
                             "--width", str(opt.width), "--height", str(opt.height),
                             "--radius", str(opt.radius), "--aoi", opt.aoi,
                             "--monsters", str(opt.monsters),
                             *(["--record", opt.record] if opt.record else []),
                             "--rooms", str(opt.rooms), "--workers", str(opt.workers),
                             "--max-clients", str(max(512, opt.clients + 8))],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    head = proc.stdout.readline().split()
    assert head[:2] == ["LISTEN", "127.0.0.1"], head
    port = int(head[2])
    addr = ("127.0.0.1", port)

    results = {"errors": []}
    barrier = threading.Barrier(opt.clients)
    bots = [Bot(addr, i, opt, barrier, results) for i in range(opt.clients)]
    t0 = time.perf_counter()
    for b in bots:
        b.start()
    for b in bots:
        b.join()
    elapsed = time.perf_counter() - t0

    # 优雅停机：写 quit 文件（Windows）/ SIGTERM（Linux），让服务端输出 SUMMARY。
    quit_file = os.path.join(os.path.dirname(os.path.abspath(opt.binary)), f"scene_server_{port}.quit")
    if os.name == "nt":
        with open(quit_file, "w") as f:
            f.write("quit")
    else:
        proc.terminate()
    try:
        proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=3)
    stderr = proc.stderr.read()
    proc.stdout.close()
    proc.stderr.close()
    try:
        os.remove(quit_file)
    except OSError:
        pass

    errors = results.get("errors", [])
    acks = sorted(sample for b in bots for sample in b.acks)
    row = {
        "monsters_per_room": opt.monsters,
        "clients": opt.clients, "rooms": opt.rooms, "workers": opt.workers,
        "seconds": round(elapsed, 2),
        "aoi": opt.aoi,
        "tick_hz": opt.tick_hz,
        "inputs_sent": sum(b.sent for b in bots),
        "deltas_recv": sum(b.recv for b in bots),
        "ack_n": len(acks),
        "ack_p50_ms": percentile(acks, 50),
        "ack_p95_ms": percentile(acks, 95),
        "ack_p99_ms": percentile(acks, 99),
        "errors": len(errors),
    }
    # 提取服务端 SUMMARY / TICK_US 行
    for line in stderr.splitlines():
        if line.startswith("SUMMARY"):
            for kv in line.split()[1:]:
                k, v = kv.split("=", 1)
                row["srv_" + k] = v
        elif line.startswith("TICK_US"):
            for kv in line.split()[1:]:
                k, v = kv.split("=", 1)
                row["srv_tickus_" + k] = v
    if proc.returncode != 0 or "srv_tickus_p99" not in row:
        raise RuntimeError(f"server failed or missing timing summary: {stderr[-500:]}")
    for k, v in row.items():
        print(f"{k}: {v}")
    if opt.csv:
        with open(opt.csv, "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=list(row.keys()))
            w.writeheader()
            w.writerow(row)
    if errors:
        for e in errors[:5]:
            print("ERR", e, file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
