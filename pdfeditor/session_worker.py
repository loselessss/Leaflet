"""Private session writer. Only the IPC thread waits for the child process."""
import json
import os
import sys


def _write_position(database, path, state, stamp):
    import sqlite3
    from contextlib import closing
    with closing(sqlite3.connect(database, timeout=2)) as db, db:
        db.execute("BEGIN IMMEDIATE")
        db.execute("CREATE TABLE IF NOT EXISTS positions(path TEXT PRIMARY KEY, state TEXT, stamp INTEGER)")
        if not db.execute("PRAGMA user_version").fetchone()[0]:
            try:
                with open(database.removesuffix(".positions.sqlite3"), encoding="utf8") as stream:
                    old = json.load(stream).get("reading_positions")
                if isinstance(old, dict):
                    db.executemany("INSERT OR IGNORE INTO positions VALUES (?,?,?)",
                                   ((key, json.dumps(value), i)
                                    for i, (key, value) in enumerate(list(old.items())[-100:])))
            except (OSError, ValueError, AttributeError):
                pass
            db.execute("PRAGMA user_version=1")
        db.execute("INSERT INTO positions VALUES (?,?,?) ON CONFLICT(path) DO UPDATE "
                   "SET state=excluded.state, stamp=excluded.stamp WHERE stamp<=excluded.stamp",
                   (path, json.dumps(state), stamp))
        db.execute("DELETE FROM positions WHERE rowid IN "
                   "(SELECT rowid FROM positions ORDER BY stamp DESC, rowid DESC LIMIT -1 OFFSET 100)")


def read_position(database, path):
    import sqlite3
    from contextlib import closing
    from pathlib import Path
    try:
        with closing(sqlite3.connect(Path(database).as_uri() + "?mode=ro", uri=True, timeout=0)) as db:
            row = db.execute("SELECT state FROM positions WHERE path=?", (path,)).fetchone()
            return json.loads(row[0]) if row else None
    except (sqlite3.Error, ValueError):
        return None


def main():
    source = sys.stdin.buffer
    for line in source:
        try:
            result = None
            kind, args, length = json.loads(line)
            data = source.read(length)
            if len(data) != length:
                return 1
            if kind == "position":
                _write_position(*args)
            elif kind == "handoff":
                from .update_session import save_handoff
                result = save_handoff(*args, data)
            else:
                raise ValueError("Unknown session request")
            error = None
        except Exception as exc:
            error = str(exc) or type(exc).__name__
        print(json.dumps([os.getpid(), error, result]), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
