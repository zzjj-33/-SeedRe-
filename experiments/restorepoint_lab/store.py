"""Transactional block-image laboratory; no real volume or device access."""

from contextlib import contextmanager
from datetime import datetime, timezone
import hashlib
import json
import os
import re
import shutil
import sqlite3
import stat
from pathlib import Path
import uuid

BLOCK_SIZE = 65536
MAX_IO = 32 * 1024 * 1024
MAX_EXPORT = 512 * 1024 * 1024
MAX_VOLUME = 1024**4
MAX_QUOTA = 8 * 1024**3
ZERO = bytes(BLOCK_SIZE)
APP_ID = 0x53524C42
FORMAT = 1
PROJECT = Path(__file__).resolve().parents[2]
DB_NAME = "restore-points.sqlite3"
MODES = ("restore", "save", "plain")
NAME = re.compile(r"[a-z0-9][a-z0-9_-]{0,55}", re.ASCII)
EVENT = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,79}", re.ASCII)


class LabError(Exception):
    """The requested laboratory operation was not accepted."""


class QuotaError(LabError):
    """The requested write would exceed the unique payload budget."""


def _type(path, *, directory=False):
    st = path.lstat()
    if getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400):
        raise LabError(f"reparse point is not allowed: {path}")
    if directory:
        valid = stat.S_ISDIR(st.st_mode)
    else:
        valid = stat.S_ISREG(st.st_mode) and st.st_nlink == 1
    if not valid:
        raise LabError(f"not an exclusive ordinary {'directory' if directory else 'file'}: {path}")


def _directory(name, *, create=False):
    if not NAME.fullmatch(name):
        raise LabError("use a short lowercase lab name; paths are not accepted")
    path = PROJECT
    for part in ("temp", "scratch", "restorepoint-lab"):
        path /= part
        if create:
            path.mkdir(exist_ok=True)
        _type(path, directory=True)
    path /= "run-" + name
    if create:
        try:
            path.mkdir()
        except FileExistsError as exc:
            raise LabError("lab already exists; choose a new lab name") from exc
    _type(path, directory=True)
    return path


def _connect(path):
    db = sqlite3.connect(path.as_uri() + "?mode=rw", uri=True, isolation_level=None, timeout=5)
    try:
        db.row_factory = sqlite3.Row
        db.execute("PRAGMA trusted_schema = OFF")
        db.execute("PRAGMA foreign_keys = ON")
        db.execute("PRAGMA synchronous = EXTRA")
        return db
    except BaseException:
        db.close()
        raise


SCHEMA = f"""
BEGIN IMMEDIATE;
PRAGMA application_id = {APP_ID};
PRAGMA user_version = {FORMAT};
CREATE TABLE points (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    parent INTEGER,
    kind TEXT NOT NULL CHECK (kind IN ('initial', 'manual', 'auto')),
    label TEXT NOT NULL,
    created_utc TEXT NOT NULL
);
CREATE TABLE state (
    singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
    name TEXT NOT NULL,
    size_bytes INTEGER NOT NULL CHECK (size_bytes > 0),
    quota_bytes INTEGER NOT NULL CHECK (quota_bytes >= {BLOCK_SIZE}),
    payload_bytes INTEGER NOT NULL DEFAULT 0 CHECK (payload_bytes >= 0 AND payload_bytes <= quota_bytes),
    mode TEXT NOT NULL DEFAULT 'restore' CHECK (mode IN ('restore', 'save', 'plain')),
    keep_auto INTEGER NOT NULL CHECK (keep_auto BETWEEN 1 AND 99),
    active INTEGER NOT NULL REFERENCES points(id),
    generation INTEGER NOT NULL DEFAULT 1,
    boot_count INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE blobs (
    digest BLOB PRIMARY KEY CHECK (length(digest) = 32),
    payload BLOB NOT NULL CHECK (length(payload) = {BLOCK_SIZE})
) WITHOUT ROWID;
CREATE TABLE point_blocks (
    point INTEGER NOT NULL REFERENCES points(id) ON DELETE CASCADE,
    idx INTEGER NOT NULL CHECK (idx >= 0),
    digest BLOB NOT NULL REFERENCES blobs(digest),
    PRIMARY KEY (point, idx)
) WITHOUT ROWID;
CREATE INDEX point_blob_usage ON point_blocks(digest);
CREATE TABLE work_blocks (
    generation INTEGER NOT NULL,
    idx INTEGER NOT NULL CHECK (idx >= 0),
    digest BLOB REFERENCES blobs(digest),
    PRIMARY KEY (generation, idx)
) WITHOUT ROWID;
CREATE INDEX work_blob_usage ON work_blocks(digest, generation);
CREATE TABLE boots (
    event TEXT PRIMARY KEY,
    receipt TEXT NOT NULL
) WITHOUT ROWID;
CREATE TRIGGER count_blob_add AFTER INSERT ON blobs
BEGIN UPDATE state SET payload_bytes = payload_bytes + length(NEW.payload) WHERE singleton = 1; END;
CREATE TRIGGER count_blob_remove AFTER DELETE ON blobs
BEGIN UPDATE state SET payload_bytes = payload_bytes - length(OLD.payload) WHERE singleton = 1; END;
"""


def _utc():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def _keep(value):
    if not isinstance(value, int) or not 1 <= value <= 99:
        raise LabError("auto-point count must be in 1..99")
    return value


class Lab:
    def __init__(self, name, path, db, on_stage=None):
        self.name = name
        self.path = path
        self._db = db
        self._on_stage = on_stage

    @classmethod
    def create(cls, name, size_bytes, quota_bytes, *, keep=5):
        if not isinstance(size_bytes, int) or not BLOCK_SIZE <= size_bytes <= MAX_VOLUME or size_bytes % BLOCK_SIZE:
            raise LabError("virtual size must be a positive 64 KiB multiple, at most 1 TiB")
        if not isinstance(quota_bytes, int) or not BLOCK_SIZE <= quota_bytes <= MAX_QUOTA:
            raise LabError("payload quota must be between 64 KiB and 8 GiB")
        keep = _keep(keep)
        lab = _directory(name, create=True)
        path = lab / DB_NAME
        with path.open("xb"):
            pass
        db = _connect(path)
        try:
            db.execute("PRAGMA auto_vacuum = INCREMENTAL")
            db.executescript(SCHEMA)
            start = db.execute("INSERT INTO points(kind, label, created_utc) VALUES ('initial', 'Initial', ?)", (_utc(),))
            db.execute(
                "INSERT INTO state (singleton, name, size_bytes, quota_bytes, keep_auto, active) VALUES (1, ?, ?, ?, ?, ?)",
                (name, size_bytes, quota_bytes, keep, start.lastrowid),
            )
            db.execute("COMMIT")
        except BaseException:
            db.close()
            raise
        return cls(name, lab, db)

    @classmethod
    def open(cls, name, *, on_stage=None):
        lab = _directory(name)
        path = lab / DB_NAME
        _type(path)
        journal = lab / (DB_NAME + "-journal")
        try:
            _type(journal)
        except FileNotFoundError:
            pass
        for suffix in ("-wal", "-shm"):
            try:
                (lab / (DB_NAME + suffix)).lstat()
            except FileNotFoundError:
                continue
            raise LabError("unexpected WAL sidecar; lab data left untouched")
        with path.open("rb") as stream:
            header = stream.read(100)
        if (len(header) != 100 or header[:16] != b"SQLite format 3\0"
                or header[18:20] != b"\x01\x01" or int.from_bytes(header[60:64], "big") != FORMAT
                or int.from_bytes(header[68:72], "big") != APP_ID):
            raise LabError("not an initialized compatible lab; file left untouched")
        db = _connect(path)
        opened = cls(name, lab, db, on_stage)
        try:
            if opened._state()["name"] != name:
                raise LabError("lab name does not match its stored identity")
            return opened
        except BaseException:
            db.close()
            raise

    def close(self):
        self._db.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    @contextmanager
    def _tx(self, *, write=False):
        self._db.execute("BEGIN IMMEDIATE" if write else "BEGIN")
        try:
            yield
            self._db.execute("COMMIT")
        except BaseException:
            if self._db.in_transaction:
                self._db.execute("ROLLBACK")
            raise

    def _stage(self, name):
        if self._on_stage is not None:
            self._on_stage(name)

    def _state(self):
        row = self._db.execute("SELECT * FROM state WHERE singleton = 1").fetchone()
        if row is None:
            raise LabError("missing lab state")
        return row

    def _point(self, point):
        if not isinstance(point, int) or not 0 < point < 2**63:
            raise LabError("invalid point ID")
        row = self._db.execute("SELECT * FROM points WHERE id = ?", (point,)).fetchone()
        if row is None:
            raise LabError(f"point {point} is not available")
        return row

    def _range(self, offset, length, state):
        if (not isinstance(offset, int) or not isinstance(length, int) or offset < 0
                or length < 0 or length > MAX_IO or offset + length > state["size_bytes"]):
            raise LabError("range outside the virtual image or above the 32 MiB request limit")

    def _point_digest(self, point, index):
        row = self._db.execute("SELECT digest FROM point_blocks WHERE point = ? AND idx = ?", (point, index)).fetchone()
        return None if row is None else row[0]

    def _view_digest(self, state, index):
        row = self._db.execute(
            "SELECT digest FROM work_blocks WHERE generation = ? AND idx = ?", (state["generation"], index)
        ).fetchone()
        return self._point_digest(state["active"], index) if row is None else row[0]

    def _load(self, digest):
        if digest is None:
            return ZERO
        row = self._db.execute("SELECT payload FROM blobs WHERE digest = ?", (digest,)).fetchone()
        if row is None or len(row[0]) != BLOCK_SIZE or hashlib.sha256(row[0]).digest() != digest:
            raise LabError("missing or damaged payload block")
        return row[0]

    def _put(self, data, remaining):
        if data == ZERO:
            return None, remaining
        digest = hashlib.sha256(data).digest()
        row = self._db.execute("SELECT payload FROM blobs WHERE digest = ?", (digest,)).fetchone()
        if row is not None:
            if data != row[0]:
                raise LabError("stored payload does not match its digest")
            return digest, remaining
        if remaining < BLOCK_SIZE:
            raise QuotaError("payload quota reached; no part of this write was committed")
        self._db.execute("INSERT INTO blobs VALUES (?, ?)", (digest, data))
        return digest, remaining - BLOCK_SIZE

    def _dirty(self, state):
        return self._db.execute("SELECT count(*) FROM work_blocks WHERE generation = ?", (state["generation"],)).fetchone()[0]

    def size_bytes(self):
        return self._state()["size_bytes"]

    def read(self, offset, length, *, point=None):
        with self._tx():
            state = self._state()
            self._range(offset, length, state)
            if point is not None:
                self._point(point)
            result = bytearray()
            while length:
                index, start = divmod(offset, BLOCK_SIZE)
                part = min(length, BLOCK_SIZE - start)
                digest = self._view_digest(state, index) if point is None else self._point_digest(point, index)
                result.extend(self._load(digest)[start:start + part])
                offset, length = offset + part, length - part
            return bytes(result)

    def write(self, offset, data):
        data = bytes(data)
        with self._tx(write=True):
            state = self._state()
            self._range(offset, len(data), state)
            remaining = state["quota_bytes"] - state["payload_bytes"]
            generation = state["generation"]
            chunks = []
            start = 0
            while start < len(data):
                index, within = divmod(offset + start, BLOCK_SIZE)
                part = min(len(data) - start, BLOCK_SIZE - within)
                if part == BLOCK_SIZE:
                    chunk = data[start:start + part]
                else:
                    current = self._load(self._view_digest(state, index))
                    chunk = current[:within] + data[start:start + part] + current[within + part:]
                chunks.append((index, chunk))
                start += part
            # The old bytes are already captured. Detach all replaced work mappings
            # before reclaiming; a later block may make room for an earlier one.
            self._db.executemany("DELETE FROM work_blocks WHERE generation = ? AND idx = ?",
                                 ((generation, index) for index, _ in chunks))
            reclaimed = False
            for index, chunk in chunks:
                try:
                    digest, remaining = self._put(chunk, remaining)
                except QuotaError:
                    if reclaimed:
                        raise
                    self._reclaim(generation)
                    reclaimed = True
                    remaining = state["quota_bytes"] - self._state()["payload_bytes"]
                    digest, remaining = self._put(chunk, remaining)
                if digest != self._point_digest(state["active"], index):
                    self._db.execute("INSERT INTO work_blocks VALUES (?, ?, ?)", (generation, index, digest))
            self._stage("write-before-commit")
        return len(data)

    def _snapshot(self, state, kind, label):
        created = self._db.execute(
            "INSERT INTO points(parent, kind, label, created_utc) VALUES (?, ?, ?, ?)",
            (state["active"], kind, label, _utc()),
        ).lastrowid
        self._db.execute(
            """
            INSERT INTO point_blocks
                SELECT ?, p.idx, p.digest FROM point_blocks p
                WHERE p.point = ? AND NOT EXISTS (
                    SELECT 1 FROM work_blocks w WHERE w.generation = ? AND w.idx = p.idx
                )
            UNION ALL
                SELECT ?, idx, digest FROM work_blocks WHERE generation = ? AND digest IS NOT NULL
            """,
            (created, state["active"], state["generation"], created, state["generation"]),
        )
        return created

    def _activate(self, point):
        self._db.execute("UPDATE state SET active = ?, generation = generation + 1 WHERE singleton = 1", (point,))

    def save(self, label, *, activate=False):
        if not label.strip() or len(label) > 96 or any(ord(c) < 32 for c in label):
            raise LabError("point label must be 1..96 printable characters")
        with self._tx(write=True):
            created = self._snapshot(self._state(), "manual", label)
            if activate:
                self._activate(created)
            self._stage("save-before-commit")
        self._stage("save-after-commit")
        return created

    def set_mode(self, mode, *, keep=None):
        if mode not in MODES:
            raise LabError("unknown mode")
        with self._tx(write=True):
            count = self._state()["keep_auto"] if keep is None else _keep(keep)
            self._db.execute("UPDATE state SET mode = ?, keep_auto = ? WHERE singleton = 1", (mode, count))

    def checkout(self, point, *, discard=False):
        with self._tx(write=True):
            self._point(point)
            if not discard and self._dirty(self._state()):
                raise LabError("unsaved changes; save and activate a point before switching, or explicitly discard them")
            self._activate(point)
            self._stage("checkout-before-commit")
        self._stage("checkout-after-commit")
        return point

    def reboot(self, event):
        if not EVENT.fullmatch(event):
            raise LabError("use a unique restart event ID (1..80 ASCII letters, digits or ._-)")
        with self._tx(write=True):
            previous = self._db.execute("SELECT receipt FROM boots WHERE event = ?", (event,)).fetchone()
            if previous is not None:
                return dict(json.loads(previous[0]), replayed=True)
            state = self._state()
            active, created, expired = state["active"], None, []
            boot_count = state["boot_count"] + 1
            if state["mode"] == "save":
                active = created = self._snapshot(state, "auto", f"Auto {boot_count}")
                self._activate(active)
                expired = [
                    r[0] for r in self._db.execute(
                        "SELECT id FROM points WHERE kind = 'auto' ORDER BY id DESC LIMIT -1 OFFSET ?", (state["keep_auto"],)
                    )
                ]
                self._db.executemany("DELETE FROM points WHERE id = ?", ((point,) for point in expired))
            elif state["mode"] == "restore":
                self._activate(active)
            self._db.execute("UPDATE state SET boot_count = ? WHERE singleton = 1", (boot_count,))
            result = dict(event=event, mode=state["mode"], boot_count=boot_count, active=active,
                          created=created, expired=expired, replayed=False)
            self._db.execute("INSERT INTO boots VALUES (?, ?)", (event, json.dumps(result)))
            self._stage("reboot-before-commit")
        self._stage("reboot-after-commit")
        return result

    def diff(self, left, right):
        with self._tx():
            self._point(left)
            self._point(right)
            changed = self._db.execute(
                """
                WITH k(idx) AS (
                    SELECT idx FROM point_blocks WHERE point = ? UNION SELECT idx FROM point_blocks WHERE point = ?
                )
                SELECT count(*) FROM k
                LEFT JOIN point_blocks a ON a.idx = k.idx AND a.point = ?
                LEFT JOIN point_blocks b ON b.idx = k.idx AND b.point = ?
                WHERE a.digest IS NOT b.digest
                """,
                (left, right, left, right),
            ).fetchone()[0]
            return dict(left=left, right=right, changed_blocks=changed, changed_block_bytes=changed * BLOCK_SIZE)

    def status(self):
        with self._tx():
            state = dict(self._state())
            state.pop("singleton")
            state["dirty_blocks"] = self._dirty(state)
            state["reclaimable_payload_bytes"] = BLOCK_SIZE * self._db.execute(
                """
                SELECT count(*) FROM blobs b
                WHERE NOT EXISTS (SELECT 1 FROM point_blocks p WHERE p.digest = b.digest)
                  AND NOT EXISTS (SELECT 1 FROM work_blocks w WHERE w.digest = b.digest AND w.generation = ?)
                """,
                (state["generation"],),
            ).fetchone()[0]
            state["points"] = [dict(row) for row in self._db.execute("SELECT * FROM points ORDER BY id")]
            return state

    def container_usage(self):
        with self._tx():
            page_size = self._db.execute("PRAGMA page_size").fetchone()[0]
            free_pages = self._db.execute("PRAGMA freelist_count").fetchone()[0]
            journal = self.path / (DB_NAME + "-journal")
            try:
                _type(journal)
                journal_bytes = journal.stat().st_size
            except FileNotFoundError:
                journal_bytes = 0
            return dict(sqlite_file_bytes=(self.path / DB_NAME).stat().st_size, journal_file_bytes=journal_bytes,
                        sqlite_reusable_page_bytes=page_size * free_pages)

    def export_raw(self, point=None):
        """Publish a new regular file for a small image, never replace a file."""
        directory = _directory(self.name)
        suffix = "current" if point is None else str(point)
        if point is not None and (not isinstance(point, int) or not 0 < point < 2**63):
            raise LabError("invalid point ID")
        output = directory / f"image-{suffix}-{uuid.uuid4().hex[:12]}.raw"
        pending = output.with_suffix(".raw.partial")
        with self._tx():
            state = self._state()
            size = state["size_bytes"]
            if size > MAX_EXPORT:
                raise LabError("raw export is limited to 512 MiB; use indexed reads for larger test images")
            if shutil.disk_usage(directory).free < size + 64 * 1024**2:
                raise LabError("not enough host space for a raw export and safety margin")
            if point is None:
                blocks = ((i, self._view_digest(state, i)) for i in range(size // BLOCK_SIZE))
            else:
                self._point(point)
                blocks = self._db.execute("SELECT idx, digest FROM point_blocks WHERE point = ? ORDER BY idx", (point,))
            with pending.open("xb") as stream:
                stream.truncate(size)
                for idx, digest in blocks:
                    if not 0 <= idx < size // BLOCK_SIZE:
                        raise LabError("mapping outside exported image")
                    if digest is not None:
                        stream.seek(idx * BLOCK_SIZE)
                        stream.write(self._load(digest))
                stream.flush()
                os.fsync(stream.fileno())
        _type(pending)
        if os.name == "nt":
            pending.rename(output)  # Windows refuses to replace an existing name.
        else:
            os.link(pending, output)
            pending.unlink()
        return output

    def _reclaim(self, generation):
        gone = self._db.execute("DELETE FROM work_blocks WHERE generation <> ?", (generation,)).rowcount
        freed = self._db.execute(
            """
            DELETE FROM blobs
            WHERE NOT EXISTS (SELECT 1 FROM point_blocks p WHERE p.digest = blobs.digest)
              AND NOT EXISTS (SELECT 1 FROM work_blocks w WHERE w.digest = blobs.digest)
            """
        ).rowcount
        return dict(obsolete_mappings=gone, reclaimed_payload_bytes=freed * BLOCK_SIZE)

    def collect(self):
        with self._tx(write=True):
            result = self._reclaim(self._state()["generation"])
            self._stage("collect-before-commit")
        self._stage("collect-after-commit")
        return result

    def verify(self):
        with self._tx():
            if [r[0] for r in self._db.execute("PRAGMA quick_check")] != ["ok"]:
                raise LabError("SQLite structure check failed")
            if self._db.execute("PRAGMA foreign_key_check").fetchone() is not None:
                raise LabError("point or work references are invalid")
            state = self._state()
            max_index = state["size_bytes"] // BLOCK_SIZE
            for table in ("point_blocks", "work_blocks"):
                if self._db.execute(f"SELECT 1 FROM {table} WHERE idx >= ? LIMIT 1", (max_index,)).fetchone():
                    raise LabError("mapping outside virtual image")
            blocks = 0
            for digest, data in self._db.execute("SELECT digest, payload FROM blobs"):
                if len(data) != BLOCK_SIZE or digest != hashlib.sha256(data).digest():
                    raise LabError("payload checksum mismatch")
                blocks += 1
            if blocks * BLOCK_SIZE != state["payload_bytes"]:
                raise LabError("payload accounting mismatch")
            return dict(ok=True, verified_payload_blocks=blocks)
