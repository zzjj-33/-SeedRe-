"""Small 5-point journal for the 64 KiB visible NTFS fixture; not a product format."""

from dataclasses import dataclass
import hashlib
import os
import struct

CLUSTER = 4096
ROOT_SIZE = CLUSTER
POINT_SIZE = 2 * CLUSTER
KEEP = 5
SLOTS = KEEP + 2
POOL_SIZE = 2 * ROOT_SIZE + SLOTS * POINT_SIZE
_ROOT_MAGIC = b"SRLROOT1"
_POINT_MAGIC = b"SRLPOIN1"
_FRAME = struct.Struct("<8sI32s")
_GEN = struct.Struct("<Q")
_REF = struct.Struct("<B32s")
_POINT = struct.Struct("<QQ")


class PoolError(ValueError):
    pass


@dataclass(frozen=True)
class Point:
    ident: int
    parent: int
    payload: bytes


@dataclass(frozen=True)
class Write:
    offset: int
    data: bytes


@dataclass(frozen=True)
class _Root:
    generation: int
    refs: tuple[tuple[int, bytes], ...]
    points: tuple[Point, ...]


def _encode(magic, body, capacity):
    if len(body) > capacity - _FRAME.size:
        raise PoolError("sample does not fit one point slot")
    prefix = _FRAME.pack(magic, len(body), hashlib.sha256(body).digest())
    return (prefix + body).ljust(capacity, b"\0")


def _decode(frame, magic):
    found, length, digest = _FRAME.unpack_from(frame)
    if found != magic or length > len(frame) - _FRAME.size:
        raise PoolError("invalid journal frame")
    body = frame[_FRAME.size:_FRAME.size + length]
    if hashlib.sha256(body).digest() != digest:
        raise PoolError("journal checksum mismatch")
    return body


def _offset(slot):
    return 2 * ROOT_SIZE + slot * POINT_SIZE


def _root_bytes(generation, refs):
    return _encode(_ROOT_MAGIC, _GEN.pack(generation) + b"".join(_REF.pack(*ref) for ref in refs), ROOT_SIZE)


def empty_pool():
    # Random unused space makes the original 64 KiB layout check unambiguous.
    # No reader or save path silently creates a fresh pool.
    return _root_bytes(0, ()) + os.urandom(POOL_SIZE - ROOT_SIZE)


def _read_catalog(pool, header):
    base = header * ROOT_SIZE
    body = _decode(pool[base:base + ROOT_SIZE], _ROOT_MAGIC)
    if len(body) < _GEN.size:
        raise PoolError("short root")
    generation, = _GEN.unpack_from(body)
    count = min(generation, KEEP)
    if generation % 2 != header or len(body) != _GEN.size + count * _REF.size:
        raise PoolError("wrong root generation or length")
    refs = tuple(_REF.iter_unpack(body[_GEN.size:]))
    slots = {slot for slot, _ in refs}
    if len(slots) != count or any(slot >= SLOTS for slot in slots):
        raise PoolError("invalid point slots")
    return generation, refs


def _verify_points(pool, generation, refs):
    points = []
    for expected, (slot, digest) in enumerate(refs, generation - len(refs) + 1):
        pos = _offset(slot)
        frame = pool[pos:pos + POINT_SIZE]
        if hashlib.sha256(frame).digest() != digest:
            raise PoolError("point slot does not match its root")
        point = _decode(frame, _POINT_MAGIC)
        if len(point) < _POINT.size:
            raise PoolError("short point")
        ident, parent = _POINT.unpack_from(point)
        if ident != expected or parent >= ident:
            raise PoolError("wrong point identity")
        points.append(Point(ident, parent, bytes(point[_POINT.size:])))
    return _Root(generation, refs, tuple(points))


def _roots(pool):
    if len(pool) != POOL_SIZE:
        raise PoolError("bad visible pool size")
    valid = []
    catalogs = []
    for header in (0, 1):
        try:
            generation, refs = _read_catalog(pool, header)
            catalogs.append(refs)
            valid.append(_verify_points(pool, generation, refs))
        except PoolError:
            continue
    if not valid:
        raise PoolError("no complete journal root")
    return max(valid, key=lambda root: root.generation), catalogs


def read_points(pool):
    return _roots(pool)[0].points


def plan_save(pool, payload, *, parent=None):
    """Return ordered body/root writes from one exclusive, frozen on-disk view.

    The caller must flush the complete body before writing and flushing the root.
    No re-planning or competing writer is allowed between the two writes.
    """
    current, catalogs = _roots(pool)
    if current.generation == (1 << 64) - 1:
        raise PoolError("point generation exhausted")
    generation = current.generation + 1
    if parent is None:
        parent = current.generation
    parents = {p.ident for p in current.points} or {0}
    if type(parent) is not int or parent not in parents:
        raise PoolError("save parent is not retained")
    # A catalog can be structurally valid while one body is missing. Do
    # not revive that stale catalog just by re-writing an identical body.
    taken = {slot for refs in catalogs for slot, _ in refs}
    free = next((slot for slot in range(SLOTS) if slot not in taken), None)
    if free is None:
        raise PoolError("no safe slot available")
    frame = _encode(_POINT_MAGIC, _POINT.pack(generation, parent) + payload, POINT_SIZE)
    refs = (*current.refs, (free, hashlib.sha256(frame).digest()))[-KEEP:]
    return Write(_offset(free), frame), Write((generation % 2) * ROOT_SIZE, _root_bytes(generation, refs))
