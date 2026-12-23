"""Closed-loop local echo benchmark. Includes Python scheduling and verification."""
import sys
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier
from time import perf_counter
import socket
from check import server, frame, verify

clients, rounds = 16, 500
start = []
gate = Barrier(clients, action=lambda: start.append(perf_counter()), timeout=10)


def worker(index):
    packet = frame(bytes([index]) * 64)
    samples = []
    with socket.create_connection(address, timeout=5) as sock:
        gate.wait()
        for _ in range(rounds):
            before = perf_counter()
            sock.sendall(packet)
            verify(sock, packet)
            samples.append((perf_counter() - before) * 1000)
    return samples


with server(sys.argv[1]) as address, ThreadPoolExecutor(clients) as pool:
    results = list(pool.map(worker, range(clients)))
    elapsed = perf_counter() - start[0]
    times = sorted(t for group in results for t in group)
    print(f"{clients} clients, {len(times)} replies, {len(times)/elapsed:.0f} replies/s")
    for p in (50, 95, 99):
        print(f"P{p} {times[len(times)*p//100 - 1]:.3f} ms")
