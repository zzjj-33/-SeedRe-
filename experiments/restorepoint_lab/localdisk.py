"""One-client, host-loopback QEMU block adapter for this lab, not a network service."""

from contextlib import suppress
import errno
import json
import secrets
import socket
import sqlite3
import struct
from threading import Event, Thread

from store import Lab, LabError, MAX_IO, QuotaError

LOOPBACK = "127.0.0.1"
OPTIONS_MAGIC = 0x49484156454F5054
OPTION_REPLY = 0x3E889045565A9
REQUEST = struct.Struct("!IHHQQI")
REQUEST_MAGIC = 0x25609513
SIMPLE_REPLY = 0x67446698
SECTOR = 512
OPT_ABORT, OPT_INFO, OPT_GO = 2, 6, 7
READ, WRITE, DISC, FLUSH = range(4)
FUA = 1


def _receive(sock, size, *, eof=False):
    data = bytearray(size)
    taken = 0
    while taken < size:
        length = sock.recv_into(memoryview(data)[taken:])
        if length == 0:
            if not taken and eof:
                return None
            raise EOFError("incomplete local block request")
        taken += length
    return bytes(data)


class LocalDisk:
    """Temporarily attach one durable test backend to one QEMU client."""

    def __init__(self, name, *, read_only=False):
        self.name = name
        self.read_only = read_only
        self._export = secrets.token_hex(16)
        self._stop = Event()
        self._peer = None
        self._error = None
        self.stats = dict(reads=0, read_bytes=0, writes=0, write_bytes=0, flushes=0, fua_writes=0, errors=0, end=None)

    def __enter__(self):
        self._listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
                self._listener.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            self._listener.bind((LOOPBACK, 0))
            self._listener.listen(1)
            self._listener.settimeout(0.25)
            self._port = self._listener.getsockname()[1]
            self._worker = Thread(target=self._serve, daemon=True, name="restorepoint-lab-localdisk")
            self._worker.start()
            return self
        except BaseException:
            self._listener.close()
            raise

    def __exit__(self, typ, *_):
        if typ is None:
            self._worker.join(4)
        stuck = self._worker.is_alive()
        self._stop.set()
        if self._peer is not None:
            with suppress(OSError):
                self._peer.shutdown(socket.SHUT_RDWR)
        self._listener.close()
        self._worker.join(4)
        if typ is None:
            if self._error is not None:
                raise RuntimeError("local block adapter failed") from self._error
            if stuck:
                raise RuntimeError("local block client did not finish")

    def blockdev(self):
        return dict(driver="nbd", server=dict(type="inet", host=LOOPBACK, port=str(self._port)),
                    export=self._export, **{"read-only": self.read_only})

    def image_argument(self):
        return "json:" + json.dumps(dict(driver="raw", file=self.blockdev()), separators=(",", ":"))

    def _open_backing(self):
        return Lab.open(self.name)

    def _serve(self):
        try:
            while not self._stop.is_set():
                try:
                    peer, address = self._listener.accept()
                    break
                except TimeoutError:
                    continue
            else:
                return
            with peer:
                self._peer = peer
                if self._stop.is_set():
                    return
                if address[0] != LOOPBACK:
                    raise ConnectionError("only a loopback block client is allowed")
                peer.settimeout(45)
                self._listener.close()
                with self._open_backing() as lab:
                    if self._negotiate(peer, lab.size_bytes()):
                        # Idle I/O is normal after attaching the disk. The owning
                        # QEMU phase owns the deadline and closes this socket on exit.
                        peer.settimeout(None)
                        self._transmit(peer, lab)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, EOFError):
            self.stats["end"] = "peer-cut"
        except Exception as exc:
            if not self._stop.is_set():
                self._error = exc

    def _negotiate(self, peer, size):
        # Fixed newstyle, no padding, no structured replies or metadata contexts.
        peer.sendall(struct.pack("!8sQH", b"NBDMAGIC", OPTIONS_MAGIC, 3))
        (flags,) = struct.unpack("!I", _receive(peer, 4))
        if not flags & 1 or flags & ~3:
            raise ConnectionError("unsupported local block handshake")
        expected = self._export.encode("ascii")
        export_flags = 1 | 4 | 8 | (2 if self.read_only else 0)  # flags, flush, FUA, optional read-only
        for _ in range(12):
            magic, option, length = struct.unpack("!QII", _receive(peer, 16))
            if magic != OPTIONS_MAGIC or length > 4096:
                raise ConnectionError("invalid local block negotiation")
            data = _receive(peer, length)

            def reply(code, payload=b""):
                peer.sendall(struct.pack("!QIII", OPTION_REPLY, option, code, len(payload)) + payload)

            if option == OPT_ABORT and length == 0:
                reply(1)
                self.stats["end"] = "abort"
                return False
            if option not in (OPT_INFO, OPT_GO):
                reply(0x80000001)  # unsupported
                continue
            name_size = int.from_bytes(data[:4], "big")
            info_offset = 4 + name_size
            if length < info_offset + 2 or length != info_offset + 2 + 2 * int.from_bytes(data[info_offset:info_offset + 2], "big"):
                reply(0x80000003)  # invalid
                continue
            if not secrets.compare_digest(expected, data[4:info_offset]):
                reply(0x80000006)  # unknown export
                continue
            reply(3, struct.pack("!HQH", 0, size, export_flags))
            reply(3, struct.pack("!HIII", 3, SECTOR, 4096, MAX_IO))
            reply(1)
            if option == OPT_GO:
                return True
        raise ConnectionError("local block negotiation did not select an export")

    def _transmit(self, peer, lab):
        size = lab.size_bytes()
        while not self._stop.is_set():
            header = _receive(peer, REQUEST.size, eof=True)
            if header is None:
                self.stats["end"] = "eof"
                return
            magic, flags, command, cookie, offset, length = REQUEST.unpack(header)
            if magic != REQUEST_MAGIC or length > MAX_IO:
                raise ConnectionError("invalid or oversized local block request")
            data = _receive(peer, length) if command == WRITE else b""
            response = b""
            error = 0
            try:
                if command in (READ, WRITE) and (length == 0 or offset % SECTOR or length % SECTOR or offset + length > size):
                    error = errno.EINVAL
                elif command == READ and flags == 0:
                    response = lab.read(offset, length)
                    self.stats["reads"] += 1
                    self.stats["read_bytes"] += length
                elif command == WRITE and flags in (0, FUA):
                    if self.read_only:
                        error = errno.EROFS
                    else:
                        # Every reply follows the durable-store commit, including FUA writes.
                        lab.write(offset, data)
                        self.stats["writes"] += 1
                        self.stats["write_bytes"] += length
                        self.stats["fua_writes"] += int(flags == FUA)
                elif command == FLUSH and (flags, offset, length) == (0, 0, 0):
                    self.stats["flushes"] += 1
                elif command == DISC and (flags, offset, length) == (0, 0, 0):
                    self.stats["end"] = "disconnect"
                    return
                else:
                    error = errno.EINVAL
            except QuotaError:
                error = errno.ENOSPC
            except (LabError, sqlite3.Error, OSError):
                error = errno.EIO
            if error:
                self.stats["errors"] += 1
            peer.sendall(struct.pack("!IIQ", SIMPLE_REPLY, error, cookie))
            if response:
                peer.sendall(response)
