"""Live spectator for the local GameNet server. No third-party Python modules."""
import argparse
import math
import random
import select
import sys
import time
import tkinter as tk
from collections import deque
from contextlib import ExitStack, closing
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from gameproto import Client, DELTA, ACTION_SKILL, ACTION_RESPAWN, pack_input
from test_scene_server import Server, merge_view

BG, PANEL, GRID = "#0b121c", "#111e2d", "#213447"
FG, MUTED, TEAL, CORAL = "#edf5fa", "#8fa8be", "#5fe2bf", "#ff937d"
SIDE, RADIUS, COUNT = 48, 10, 18


class Spectator:
    def __init__(self, root, address, stack):
        self.root = root
        self.clients = []
        self.room = self.index = self.seq = self.tick = 0
        self.latency = deque(maxlen=80)
        self.rng = random.Random(42)
        self.paused = False
        self.focus_only = False
        self.log = deque(maxlen=5)
        self.next_send = time.monotonic()
        self.frames = 0
        for i in range(2 * COUNT):
            c = stack.enter_context(closing(Client(address, f"actor{i}")))
            c.join(room=i // COUNT)
            c.view = {e[0]: e for e in c.recv().entities}
            c.sent = {}
            self.clients.append(c)
        root.title("GameNet   /   场景服实时观测")
        root.resizable(False, False)
        self.canvas = tk.Canvas(root, width=944, height=668, bg=BG, highlightthickness=0)
        self.canvas.pack()
        self.canvas.bind("<Button-1>", self.click)
        root.bind("<space>", lambda _: self.toggle())
        root.bind("<Tab>", lambda _: self.switch())
        root.bind("<Escape>", lambda _: root.destroy())
        self.update()

    def group(self):
        return self.clients[self.room * COUNT:(self.room + 1) * COUNT]

    def actor(self):
        return self.clients[self.room * COUNT + self.index]

    def switch(self):
        self.room ^= 1
        self.log.clear()

    def toggle(self):
        self.paused = not self.paused

    def click(self, event):
        x, y = event.x, event.y
        if 654 <= x <= 910:
            if 92 <= y <= 132:
                if (x >= 782) != bool(self.room):
                    self.switch()
            elif 548 <= y <= 586:
                self.focus_only = not self.focus_only
            elif 598 <= y <= 636:
                self.toggle()
        if 32 <= x <= 608 and 66 <= y <= 642:
            for i, c in enumerate(self.group()):
                px, py = self.xy(c.view[c.id])
                if math.hypot(px - x, py - y) < 14:
                    self.index = i
                    self.log.clear()
                    break

    def poll(self):
        ready, _, _ = select.select([c.sock for c in self.clients], [], [], 0)
        for c in self.clients:
            if c.sock not in ready:
                continue
            while True:
                try:
                    msg = c.recv(timeout=0)
                except BlockingIOError:
                    break
                if msg.type != DELTA:
                    raise RuntimeError("unexpected server message")
                self.frames += 1
                self.tick = max(self.tick, msg.tick)
                merge_view(c.view, msg)
                if msg.ack_seq in c.sent:
                    self.latency.append((time.monotonic() - c.sent[msg.ack_seq]) * 1000)
                    c.sent = {k: t for k, t in c.sent.items() if k > msg.ack_seq}
                if c is self.actor():
                    for ids, label in [(msg.enter, "进入视野"), (msg.leave, "离开视野")]:
                        for eid in ids:
                            self.log.appendleft(f"{msg.tick:05}    #{eid:02}   {label}")
        now = time.monotonic()
        if not self.paused and now >= self.next_send:
            self.next_send = now + .18
            self.seq += 1
            for c in self.clients:
                _, x, y, hp, *_ = c.view[c.id]
                def step(pos):
                    return 1 if pos < 3 else -1 if pos > SIDE - 4 else self.rng.choice([-1, 0, 1])
                act = ACTION_RESPAWN if not hp else ACTION_SKILL if self.rng.random() < .17 else 0
                c.sock.settimeout(.2)
                c.sent[self.seq] = time.monotonic()
                skill = (3 if self.rng.random() < .22 else 1) if act == ACTION_SKILL else 0
                c.send(pack_input(self.seq, 0, step(x), step(y), act, skill))

    @staticmethod
    def xy(e):
        return 38 + 12 * e[1], 72 + 12 * e[2]

    def draw(self):
        cv = self.canvas
        cv.delete("all")
        def text(x, y, s, size=11, color=FG, bold=False):
            cv.create_text(x, y, text=s, fill=color, anchor="w",
                           font=("Microsoft YaHei UI", size, "bold" if bold else "normal"))
        def box(x, y, w, h, color):
            cv.create_rectangle(x, y, x+w, y+h, fill=color, outline="")
        box(32, 66, 576, 576, PANEL)
        c = self.actor()
        x, y = self.xy(c.view[c.id])
        r = RADIUS * 12
        cv.create_oval(x-r, y-r, x+r, y+r, fill="#14343d", outline=TEAL, dash=(4, 4))
        for i in range(0, 577, 48):
            cv.create_line(32+i, 66, 32+i, 642, fill=GRID)
            cv.create_line(32, 66+i, 608, 66+i, fill=GRID)
        monsters = {}
        for observer in ([c] if self.focus_only else self.group()):
            monsters.update({eid:e for eid,e in observer.view.items() if eid >= 1000000000})
        for e in monsters.values():
            px, py = self.xy(e)
            cv.create_polygon(px,py-10,px+9,py,px,py+10,px-9,py,
                              fill="#f3c56a" if e[3] else GRID, outline=BG)
            box(px-9,py-14,18*e[3]/100,3,"#f3c56a")
        for a in self.group():
            if a.id not in c.view and self.focus_only:
                continue
            e = c.view.get(a.id, a.view[a.id])
            px, py = self.xy(e)
            color = TEAL if a is c else CORAL if a.id in c.view else "#637d98"
            if a is c:
                cv.create_oval(px-13, py-13, px+13, py+13, outline=TEAL, width=2)
            cv.create_oval(px-7, py-7, px+7, py+7, fill=color, outline=BG, width=2)
            box(px-9, py-13, 18, 3, BG)
            box(px-9, py-13, 18*e[3]/100, 3, color)
            text(px+10, py+3, str(a.id), 8, color)
        # Clip the radius at map boundaries.
        box(0, 0, 32, 668, BG)
        box(608, 0, 336, 668, BG)
        box(32, 0, 576, 66, BG)
        text(32, 33, "GameNet", 18, TEAL, True)
        text(164, 35, "实时场景观测   /   AOI", 12, FG, True)
        text(439, 36, f"TICK  {self.tick:06}    20 Hz", 10, MUTED)
        box(32, 642, 576, 26, BG)
        box(636, 26, 292, 626, PANEL)
        text(654, 57, "房间监视器", 15, FG, True)
        text(822, 59, "●  本地 TCP", 10, TEAL)
        for i in range(2):
            box(654+130*i, 92, 126, 40, TEAL if i == self.room else GRID)
            text(684+130*i, 112, f"房间  0{i+1}", 11, BG if self.room == i else FG, True)
        text(654, 162, f"选中玩家   #{c.id:02}", 13, TEAL, True)
        text(654, 191, f"生命 {c.view[c.id][3]}    法力 {c.view[c.id][4]}    击杀 {c.view[c.id][5]}", 10)
        text(654, 224, f"视野内实体   {len(c.view)-1}   ·   金色菱形为怪物", 11, CORAL, True)
        text(654, 251, "点击地图上的玩家切换观察视角", 10, MUTED)
        box(654, 273, 256, 1, GRID)
        value = sorted(self.latency)[len(self.latency)//2] if self.latency else 0
        text(654, 302, f"确认延迟 P50     {value:.1f} ms", 11, FG, True)
        text(654, 327, "两房间最近 80 次确认，含界面轮询", 9, MUTED)
        for i, ms in enumerate(self.latency):
            h = min(44, ms * .4)
            box(654+i*3.2, 389-h, 2, h, TEAL)
        text(654, 413, "视野事件    /    帧号 · 玩家", 10, MUTED)
        for i, line in enumerate(self.log):
            text(654, 439+21*i, line, 10)
        for top, label in [(548, "显示全房间" if self.focus_only else "仅看选中玩家视野"),
                           (598, "继续输入   Space" if self.paused else "暂停输入   Space")]:
            box(654, top, 256, 38, GRID)
            text(712, top+19, label, 10, FG, True)

    def update(self):
        self.poll()
        self.draw()
        self.root.after(32, self.update)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("binary", nargs="?", default=str(Path(__file__).resolve().parents[1] / "build" / "scene_server.exe"))
    ap.add_argument("--smoke", action="store_true")
    args = ap.parse_args()
    with ExitStack() as stack:
        balance = Path(__file__).resolve().parents[1]/"data"/"balance.lua"
        srv = stack.enter_context(Server("--monsters","4","--lua",str(balance),"--rooms", "2", "--workers", "2", "--width", str(SIDE),
                                         "--height", str(SIDE), "--radius", str(RADIUS), binary=args.binary))
        window = tk.Tk()
        if args.smoke:
            window.withdraw()
        app = Spectator(window, srv.addr, stack)
        if args.smoke:
            window.after(400, app.switch)
            window.after(800, app.toggle)
            window.after(1100, app.toggle)
            window.after(1800, window.destroy)
        window.mainloop()
        if args.smoke:
            assert app.room == 1 and app.seq >= 4 and app.latency and app.frames >= 100
            for i, actor in enumerate(app.clients):
                assert {i for i in actor.view if i < 1000000000} <= {p.id for p in app.clients[i//COUNT*COUNT:(i//COUNT+1)*COUNT]}
            assert any(i >= 1000000000 for c in app.clients for i in c.view)
            print("PASS spectator", app.frames, "live deltas")
