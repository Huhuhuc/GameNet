"""Offline settlement: verified recording -> SQL -> restore file and optional Redis ranking."""
import argparse
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess


def collect(path):
    names, latest = {}, {}
    with path.open(encoding="utf-8") as src:
        for line in src:
            row = line.split()
            if row[0] == "N":
                names[row[1]] = row[2]
            elif row[0] == "S" and row[2] in names:
                latest[names[row[2]]] = tuple(map(int, row[3:]))
    return sorted((name, *data) for name, data in latest.items())


def settle(args):
    subprocess.run([args.replay, str(args.record)], check=True)
    rows = collect(args.record)
    key = hashlib.sha256(args.record.read_bytes()).hexdigest()
    if args.mysql:
        import pymysql
        db = pymysql.connect(host=os.getenv("MYSQL_HOST","127.0.0.1"),
                             user=os.environ["MYSQL_USER"], password=os.environ["MYSQL_PASSWORD"],
                             database=os.getenv("MYSQL_DATABASE","gamenet"))
        name_type = "VARCHAR(31) CHARACTER SET ascii COLLATE ascii_bin"
        param = "%s"
    else:
        db = sqlite3.connect(args.db)
        name_type, param = "TEXT", "?"
    try:
        cur = db.cursor()
        cur.execute("CREATE TABLE IF NOT EXISTS settled (digest CHAR(64) PRIMARY KEY)")
        cur.execute(f"CREATE TABLE IF NOT EXISTS profiles (name {name_type} PRIMARY KEY, "
                    "x INT, y INT, hp BIGINT, mp BIGINT, score BIGINT)")
        db.commit()
        cur.execute("START TRANSACTION" if args.mysql else "BEGIN IMMEDIATE")
        cur.execute(f"SELECT digest FROM settled WHERE digest={param}", (key,))
        if cur.fetchone() is None:
            cur.execute(f"INSERT INTO settled VALUES ({param})", (key,))
            for row in rows:
                cur.execute(f"DELETE FROM profiles WHERE name={param}", (row[0],))
                cur.execute("INSERT INTO profiles VALUES (" + ",".join([param]*6) + ")", row)
        db.commit()
        cur.execute("SELECT name,x,y,hp,mp,score FROM profiles ORDER BY score DESC,name ASC")
        ranking = cur.fetchall()
    finally:
        db.close()
    if args.redis:
        import redis
        cache = redis.Redis.from_url(os.environ["REDIS_URL"])
        with cache.pipeline(transaction=True) as tx:
            tx.delete("gamenet:ranking")
            if ranking:
                tx.zadd("gamenet:ranking", {r[0]:r[-1] for r in ranking})
            tx.execute()
    tmp = args.export.with_suffix(".writing")
    with tmp.open("w",encoding="ascii") as out:
        for row in ranking:
            print(*row, file=out)
    tmp.replace(args.export)
    for i, row in enumerate(ranking[:10],1):
        print(f"{i:2}. {row[0]:16} {row[-1]} kills")


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("record", type=Path)
    p.add_argument("--replay", default="build/replay.exe" if os.name == "nt" else "build/replay")
    p.add_argument("--db", default="profiles.db")
    p.add_argument("--export", type=Path, default=Path("profiles.txt"))
    p.add_argument("--mysql", action="store_true")
    p.add_argument("--redis", action="store_true")
    args = p.parse_args()
    if len({Path(v).resolve() for v in (args.record,args.db,args.export,args.export.with_suffix(".writing"))}) != 4:
        p.error("use separate paths for recording, database and profile export")
    settle(args)
