"""Two live clients, one local server. Run from GameNet with python tests/demo.py build/scene_server.exe."""
import time
from contextlib import closing
from gameproto import Client, ACTION_SKILL, pack_input, DELTA, SNAPSHOT
from test_scene_server import Server


def wait_for(client, predicate):
    end = time.monotonic() + 3
    while time.monotonic() < end:
        msg = client.recv(timeout=2)
        if msg.type == DELTA and predicate(msg):
            return msg
    raise TimeoutError("expected scene update")


def show():
    with Server("--width", "8", "--height", "8", "--radius", "6", "--grace-ms", "800") as srv:
        with closing(Client(srv.addr, "A")) as a, closing(Client(srv.addr, "B")) as b:
            a.join()
            a.recv()
            welcome = b.join()
            b.recv()
            enter = wait_for(a, lambda m: b.id in m.enter)
            print(f"[tick {enter.tick}] A sees B enter, id={b.id}")
            a.send(pack_input(1, 0, -1, 0, ACTION_SKILL, 1))
            hit = wait_for(a, lambda m: m.ack_seq == 1)
            target = next(e for e in hit.upd if e[0] == b.id)
            if target[3] != 75:
                raise ValueError("unexpected combat state")
            print(f"[tick {hit.tick}] A moves and casts, B HP 100 -> {target[3]}, ACK={hit.ack_seq}")
            b.close()
            time.sleep(.15)
            with closing(Client(srv.addr)) as resumed:
                result = resumed.resume(b.id, welcome.ticket)
                snap = resumed.recv()
                if snap.type != SNAPSHOT or result.id != b.id or target not in snap.entities:
                    raise ValueError("state not restored")
                print(f"[tick {snap.tick}] B reconnects, id={result.id}, HP={target[3]}, snapshot verified")
            leave = wait_for(a, lambda m: b.id in m.leave)
            print(f"[tick {leave.tick}] grace expired, A sees B leave")


if __name__ == "__main__":
    show()
