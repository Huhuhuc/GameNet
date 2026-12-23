"""Run a real battle, hot reload rules, replay it and restore both characters."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import time
from contextlib import closing
from gameproto import Client, pack_input, ACTION_SKILL
from test_scene_server import Server

binary, replay = map(Path,sys.argv[1:3])
tool = Path(__file__).resolve().parents[1]/"tools"/"profiles.py"


def shutdown(srv):
    if os.name == "nt":
        marker = binary.parent/f"scene_server_{srv.addr[1]}.quit"
        marker.touch()
        try:
            assert srv.proc.wait(timeout=5) == 0
        finally:
            marker.unlink(missing_ok=True)
    else:
        srv.proc.terminate()
        assert srv.proc.wait(timeout=5) == 0


def wait_ack(c, seq):
    for _ in range(100):
        m = c.recv(timeout=2)
        if m.ack_seq == seq:
            return m
    raise AssertionError("missing confirmation")


def campaign(root):
    path, rules = root/"match.gn", root/"rules.lua"
    rules.write_text("return {power=100,armor=0,boost=50,duration=40}")
    opts = ["--rooms","2","--workers","2","--width","8","--height","8","--radius","12"]
    with Server(*opts,"--record",str(path),"--lua",str(rules)) as srv, \
            closing(Client(srv.addr,"Alice")) as a, closing(Client(srv.addr,"Bob")) as b:
        a.join(room=1)
        a.recv()
        b.join(room=1)
        b.recv()
        a.recv()
        a.send(pack_input(1,0,-1,0,ACTION_SKILL,3) + pack_input(2,0,0,0,ACTION_SKILL,1))
        hit = wait_ack(a,2)
        assert next(e for e in hit.upd if e[0]==b.id)[3] == 63
        rules.write_text("return {power=400,armor=0,boost=0,duration=40}")
        time.sleep(1.25)
        a.send(pack_input(3,0,-1,0,ACTION_SKILL,1))
        hit = wait_ack(a,3)
        assert next(e for e in hit.upd if e[0]==a.id)[5] == 1
        rules.write_text("return {broken")
        time.sleep(1.2)
        a.send(pack_input(4,0,0,0))
        wait_ack(a,4)
        shutdown(srv)
    assert "retained previous rules" in srv._summary
    for impl in ["grid","quadtree","bruteforce"]:
        subprocess.run([replay,path,impl],check=True)
    damaged = root/"damaged.gn"
    damaged.write_text(path.read_text().replace(" 63 50 0"," 64 50 0",1))
    assert subprocess.run([replay,damaged],capture_output=True).returncode != 0
    export = root/"profiles.txt"
    cmd = [sys.executable,tool,path,"--replay",replay,"--db",root/"save.db","--export",export]
    if os.getenv("GAMENET_SERVICE_TEST") == "1":
        cmd += ["--mysql","--redis"]
    for _ in range(2):
        subprocess.run(cmd,check=True)
    if "--redis" in cmd:
        import redis
        assert redis.Redis.from_url(os.environ["REDIS_URL"]).zscore("gamenet:ranking","Alice")==1
    assert export.read_text().splitlines()[0].startswith("Alice ")
    with Server(*opts,"--restore",str(export)) as srv, closing(Client(srv.addr,"Alice")) as a:
        a.join(room=1)
        me = a.recv().entities[0]
        assert me[1] == 5 and me[-1] == 1
    print("PASS hot reload, rollback, replay, corruption detection, settlement, restore")


with tempfile.TemporaryDirectory() as tmp:
    campaign(Path(tmp))
