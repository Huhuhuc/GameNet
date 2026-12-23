#!/usr/bin/env python3
"""管线工具：把设计配置（CSV/JSON）导出成服务端可直接加载的二进制配置表。

输入：
    data/config.json  大地图/全局参数
    data/skills.csv   技能表（首行表头，逗号分隔）
输出：
    data/game_config.bin  —— 一个小端二进制格式，C++ 侧 game::ConfigFile 读取。

二进制格式（全部小端）：
    magic "GNCF" (4B)
    version u32
    width/height/view_radius/tick_hz/max_hp/max_mp/move_speed/mp_regen  各 u32
    skill_count u32，随后每项：
        id u32, damage u32, cost_mp u32, cooldown_ms u32, range u32,
        name_len u16, name bytes

用法：
    python scripts/export_tables.py [--data data] [--out data/game_config.bin]
    python scripts/export_tables.py --check     # 只校验不写
"""
import argparse
import csv
import json
import os
import struct
import sys

MAGIC = b"GNCF"
VERSION = 1


def load_config(path):
    with open(path, "r", encoding="utf-8") as f:
        cfg = json.load(f)
    need = ["width", "height", "view_radius", "tick_hz", "max_hp", "max_mp", "move_speed", "mp_regen"]
    for k in need:
        if k not in cfg:
            raise ValueError(f"config.json missing field: {k}")
        if not isinstance(cfg[k], int) or cfg[k] < 0:
            raise ValueError(f"config.json field {k} must be a non-negative int")
    if cfg["width"] < 1 or cfg["height"] < 1 or cfg["view_radius"] < 0 or cfg["tick_hz"] < 1:
        raise ValueError("config.json: width/height/tick_hz must be positive")
    return cfg


def load_skills(path):
    skills = []
    with open(path, "r", encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)
        need = {"id", "name", "damage", "cost_mp", "cooldown_ms", "range"}
        missing = need - set(reader.fieldnames or [])
        if missing:
            raise ValueError(f"skills.csv missing columns: {sorted(missing)}")
        seen = set()
        for n, row in enumerate(reader, start=2):
            try:
                sk = {
                    "id": int(row["id"]),
                    "name": row["name"],
                    "damage": int(row["damage"]),
                    "cost_mp": int(row["cost_mp"]),
                    "cooldown_ms": int(row["cooldown_ms"]),
                    "range": int(row["range"]),
                }
            except (TypeError, ValueError) as e:
                raise ValueError(f"skills.csv line {n}: bad number ({e})")
            if sk["id"] in seen:
                raise ValueError(f"skills.csv line {n}: duplicate id {sk['id']}")
            seen.add(sk["id"])
            if len(sk["name"].encode("utf-8")) > 255:
                raise ValueError(f"skills.csv line {n}: name too long")
            skills.append(sk)
    return skills


def encode(cfg, skills):
    out = bytearray()
    out += MAGIC
    out += struct.pack("<I", VERSION)
    for k in ["width", "height", "view_radius", "tick_hz", "max_hp", "max_mp", "move_speed", "mp_regen"]:
        out += struct.pack("<I", cfg[k])
    out += struct.pack("<I", len(skills))
    for sk in skills:
        out += struct.pack("<IIIII", sk["id"], sk["damage"], sk["cost_mp"], sk["cooldown_ms"], sk["range"])
        name = sk["name"].encode("utf-8")
        out += struct.pack("<H", len(name)) + name
    return bytes(out)


def main():
    base = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default=os.path.join(base, "data"))
    ap.add_argument("--out", default=os.path.join(base, "data", "game_config.bin"))
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    cfg = load_config(os.path.join(args.data, "config.json"))
    skills = load_skills(os.path.join(args.data, "skills.csv"))
    blob = encode(cfg, skills)
    if args.check:
        # 校验输出（若存在）
        if os.path.exists(args.out):
            with open(args.out, "rb") as f:
                old = f.read()
            if old != blob:
                print(f"EXPIRED: {args.out} differs from source tables", file=sys.stderr)
                return 1
        print(f"OK: config valid, {len(skills)} skills, encoded {len(blob)} bytes")
        return 0
    tmp = args.out + ".tmp"
    with open(tmp, "wb") as f:
        f.write(blob)
    os.replace(tmp, args.out)
    print(f"wrote {args.out}: {len(blob)} bytes, {len(skills)} skills, {cfg['width']}x{cfg['height']} r={cfg['view_radius']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
