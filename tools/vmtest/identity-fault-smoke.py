"""Actual-kernel target hot-unplug / cloned GPT identity regression.

Only freshly created raw disks below project temp/bench are attached. No host
physical disk, existing VM, host BCD, or host reboot is used. Keeps evidence.
"""
from __future__ import annotations
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import time
import uuid
import zlib

ROOT = Path(__file__).resolve().parents[2]
BIN = Path(r'D:\Prog\ProgIDE\msys64\mingw64\bin')
QEMU = Path(r'D:\Prog\ProgIDE\Qemu\bin')
OFFSET, SIZE, IMAGE_OFFSET = 105906176, 716800000, 822706176
TARGET_GUID = 'a1b2c3d4-e5f6-0718-293a-4b5c6d7e8f90'


def call(*args, cwd=None):
    subprocess.run([str(x) for x in args], cwd=cwd, check=True, creationflags=subprocess.CREATE_NO_WINDOW)


def partition_hash(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        f.seek(OFFSET); left = SIZE
        while left:
            b = f.read(min(left, 8 << 20))
            if not b: raise RuntimeError('short virtual disk')
            h.update(b); left -= len(b)
    return h.hexdigest()


def gpt(path, parts):
    sectors = path.stat().st_size // 512
    entries = bytearray(128 * 128)
    disk_guid = uuid.uuid4().bytes_le
    for i, (start, length, _) in enumerate(parts):
        o = i * 128
        entries[o:o+16] = uuid.UUID('ebd0a0a2-b9e5-4433-87c0-68b6b72699c7').bytes_le
        entries[o+16:o+32] = (uuid.UUID(TARGET_GUID) if i == 1 else uuid.uuid4()).bytes_le
        struct.pack_into('<QQ', entries, o+32, start, start+length-1)
    def header(lba, backup, entry_lba):
        b = bytearray(512); b[:8] = b'EFI PART'
        struct.pack_into('<II', b, 8, 0x10000, 92)
        struct.pack_into('<QQQQ', b, 24, lba, backup, 34, sectors-34)
        b[56:72] = disk_guid
        struct.pack_into('<QIII', b, 72, entry_lba, 128, 128, zlib.crc32(entries))
        struct.pack_into('<I', b, 16, zlib.crc32(b[:92]))
        return b
    with path.open('r+b') as f:
        mbr = bytearray(512); mbr[446+4] = 0xee
        struct.pack_into('<II', mbr, 446+8, 1, sectors-1); mbr[510:512] = b'\x55\xaa'
        f.write(mbr); f.write(header(1, sectors-1, 2)); f.write(entries)
        f.seek((sectors-33)*512); f.write(entries); f.write(header(sectors-1, 1, sectors-33))


class Qmp:
    def __init__(self, port):
        self.socket = socket.create_connection(('127.0.0.1', port), timeout=5)
        self.file = self.socket.makefile('rwb', buffering=0)
        self.events = []
        self.receive(); self.command('qmp_capabilities')
    def receive(self):
        line = self.file.readline()
        if not line: raise RuntimeError('QMP disconnected')
        return json.loads(line)
    def command(self, name, arguments=None):
        request = {'execute': name}
        if arguments: request['arguments'] = arguments
        self.file.write(json.dumps(request).encode()+b'\n')
        while True:
            response = self.receive()
            if 'event' in response: self.events.append(response); continue
            if 'error' in response: raise RuntimeError('QMP ' + str(response['error']))
            if 'return' in response: return response['return']
    def close(self): self.file.close(); self.socket.close()


def boot(work, name, disks, unplug=False, expected='ambiguous'):
    # Reserve a loopback-only ephemeral QMP port, never exposes a remote endpoint.
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0)); port = s.getsockname()[1]
    log = work / (name+'.log')
    args = [QEMU/'qemu-system-x86_64.exe', '-accel', 'tcg,thread=multi', '-cpu', 'max', '-m', '1024',
            '-kernel', ROOT/'bootfiles/vmlinuz-zjrestore', '-initrd', ROOT/'bootfiles/initramfs-zjrestore.cpio.gz',
            '-append', 'console=ttyS0,115200 loglevel=3', '-no-reboot', '-nographic',
            '-qmp', 'tcp:127.0.0.1:%d,server=on,wait=off' % port,
            '-device', 'virtio-scsi-pci,id=scsi0']
    for i, (path, serial, node) in enumerate(disks):
        if path.parent != work or path.suffix != '.raw' or path.is_symlink() or path.is_junction():
            raise RuntimeError('disk outside disposable workspace')
        device = 'scsi-hd,drive=d%d,bus=scsi0.0,scsi-id=%d,id=%s' % (i, i, node)
        if serial: device += ',serial=' + serial
        args += ['-drive', 'file=%s,if=none,id=d%d,format=raw' % (path, i), '-device', device]
    with log.open('wb') as out:
        env = os.environ.copy(); env['TEMP'] = env['TMP'] = str(work)
        p = subprocess.Popen([str(x) for x in args], stdout=out, stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL, env=env, creationflags=subprocess.CREATE_NO_WINDOW)
        qmp = None; removed = False; selected = False; deadline = time.monotonic()+150
        try:
            while p.poll() is None and time.monotonic() < deadline:
                txt = log.read_text(encoding='utf-8', errors='replace')
                if unplug and not removed and 'target dev:' in txt and '(unique identity verified)' in txt:
                    selected = True; qmp = Qmp(port)
                    qmp.command('stop')
                    qmp.command('device_del', {'id': 'target'})
                    qmp.command('cont'); removed = True
                time.sleep(.02)
            if p.poll() is None: raise RuntimeError('QEMU timeout: ' + str(log))
            if unplug:
                if not selected or not removed: raise RuntimeError('did not actually unplug after discovery')
                if not any(e.get('event') == 'DEVICE_DELETED' and e.get('data', {}).get('device') == 'target' for e in qmp.events):
                    raise RuntimeError('QMP did not confirm actual target deletion')
                # Query after deletion to drain pending events, before QEMU exits if possible.
                (work/(name+'-qmp.json')).write_text(json.dumps(qmp.events, indent=2), encoding='utf-8')
        finally:
            if qmp: qmp.close()
            if p.poll() is None: p.kill(); p.wait()
    txt = log.read_text(encoding='utf-8', errors='replace')
    if 'RESTORE DONE:' in txt or 'apply rc=0' in txt:
        raise RuntimeError('unexpected success in fault case: ' + str(log))
    if unplug:
        if not any(x in txt for x in ('target identity changed/unreadable', 'no partition has the complete target identity', 'target partition not uniquely verified', 'CAPS result=MISSING: target-not-blockdev')):
            raise RuntimeError('missing identity refusal after unplug: ' + str(log))
    elif expected == 'missing':
        if 'no partition has the complete target identity' not in txt:
            raise RuntimeError('changed MBR signature not refused: ' + str(log))
    elif expected == 'selected':
        # Disposable FAT target/no ~new: NTFS mount or marker check stops before
        # exchange. This proves actual kernel selection, not Windows bootability.
        if '(unique identity verified)' not in txt or not any(x in txt for x in ('swap rc=1 ', 'swap rc=2 ')):
            raise RuntimeError('no-serial MBR did not reach unique selection + safe stop: ' + str(log))
        # Console formatter can wrap immediately after guid=; don't mistake
        # that display-only line break for an absent identity.
        if 'serial=n/a(no-readable-serial)' not in txt or 'mbr:78563412 verdict=ok-guid' not in txt:
            raise RuntimeError('MBR test did not really exercise absent serial + typed signature')
    elif 'target identity is ambiguous' not in txt:
        raise RuntimeError('cloned GUID not rejected as ambiguous: ' + str(log))
    print(name+': PASS', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work', type=Path, default=ROOT/'temp/bench'/('identity-fault-'+time.strftime('%Y%m%d-%H%M%S')))
    parser.add_argument('--mbr-no-serial', action='store_true', help='exercise existing MBR signatures without virtual hardware serials')
    args = parser.parse_args(); work = args.work.absolute()
    bench = ROOT/'temp/bench'
    if not work.is_relative_to(bench) or work == bench or work.exists():
        raise RuntimeError('must use a NEW directory inside project temp/bench')
    for parent in work.parents:
        if parent == ROOT.parent: break
        if parent.exists() and (parent.is_junction() or parent.is_symlink()): raise RuntimeError('reparse ancestor')
    work.mkdir(parents=True)
    for key in list(os.environ):
        if key.startswith('ZJ_DRILL_'): del os.environ[key]
    spec = importlib.util.spec_from_file_location('drill', ROOT/'tools/vmtest/mk-drill.py')
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    mod.BASE = str(work); mod.IMG = str(work/'target.raw')
    start, size, label = mod.PARTS[-1]; mod.PARTS[-1] = (start, size-33, label)
    mod.CONF_TXT = mod.CONF_TXT.replace('repair_boot=1','repair_boot=0').replace('esp_index=2','esp_index=0').replace('ea_index=3','ea_index=0')+'contract_version=1\n'
    if args.mbr_no_serial:
        mod.CONF_TXT = mod.CONF_TXT.replace('target_disk_serial=QEMU-DRILL-0001', 'target_disk_serial=') + \
            'target_guid=mbr:78563412\nengine=swap\n'
    if mod.main(): raise RuntimeError('fixture build failed')
    target = work/'target.raw'; decoy = work/'decoy.raw'
    call(BIN/'mdel.exe','-i',str(target)+'@@%d'%OFFSET,'::_seedre-drill.log')
    shutil.copyfile(target, decoy)
    call(BIN/'mdel.exe','-i',str(decoy)+'@@%d'%IMAGE_OFFSET,'::SeedRecover/restore-task.conf')
    before = partition_hash(decoy)
    if args.mbr_no_serial:
        def signature(path, value):
            # Only disposable paths already checked by this fixture/boot helper.
            if path.parent != work or path.is_symlink() or path.is_junction():
                raise RuntimeError('signature fixture outside bench')
            with path.open('r+b') as f:
                f.seek(440); f.write(struct.pack('<I', value))
        signature(target, 0x78563412); signature(decoy, 0x11223344)
        boot(work, 'mbr-no-serial-valid', [(decoy, None, 'decoy'), (target, None, 'target')], expected='selected')
        boot(work, 'mbr-no-serial-reversed', [(target, None, 'target'), (decoy, None, 'decoy')], expected='selected')
        clone = work/'clone.raw'; shutil.copyfile(target, clone)
        boot(work, 'mbr-no-serial-clone', [(clone, None, 'clone'), (target, None, 'target')])
        signature(target, 0x11223344)
        boot(work, 'mbr-no-serial-changed', [(target, None, 'target'), (decoy, None, 'decoy')], expected='missing')
        for image in (target, decoy, clone):
            if partition_hash(image) != before: raise RuntimeError('MBR identity test changed target/non-target partition')
        original = hashlib.sha256(Path(mod.WIM).read_bytes()).hexdigest()
        for image in (target, decoy, clone):
            out = image.stem+'-image-check.wim'
            call(BIN/'mcopy.exe','-o','-i',str(image)+'@@%d'%IMAGE_OFFSET,'::images/test.wim',out,cwd=work)
            if hashlib.sha256((work/out).read_bytes()).hexdigest() != original: raise RuntimeError('source WIM changed')
        print('identity-fault-smoke: PASS (actual MBR no-serial selection/order/clone/change; partitions and WIM preserved)', flush=True)
        print('evidence='+str(work), flush=True)
        return
    boot(work,'hot-unplug-after-selection',[(decoy,'QEMU-DECOY-0002','decoy'),(target,'QEMU-DRILL-0001','target')], True)
    if partition_hash(decoy) != before or partition_hash(target) != before:
        raise RuntimeError('hot-unplug changed target/non-target before the write gate')
    # Same GUID, different serial: GUID wins, but uniqueness must still fail closed.
    gpt(decoy,mod.PARTS)
    conf = work/'cloned-task.conf'
    conf.write_text(mod.CONF_TXT.replace('pt_type=mbr','pt_type=gpt')+'target_guid='+TARGET_GUID+'\n', encoding='utf-8')
    call(BIN/'mcopy.exe','-o','-i',str(decoy)+'@@%d'%IMAGE_OFFSET,str(conf),'::SeedRecover/restore-task.conf')
    clone = work/'clone.raw'; shutil.copyfile(decoy, clone)
    boot(work,'cloned-guid-different-serial',[(decoy,'QEMU-DECOY-0002','decoy'),(clone,'QEMU-DRILL-0001','target')])
    if partition_hash(decoy) != before or partition_hash(clone) != before: raise RuntimeError('cloned GUID changed target partitions')
    original = hashlib.sha256(Path(mod.WIM).read_bytes()).hexdigest()
    for image in (target, decoy, clone):
        out = image.stem+'-image-check.wim'
        call(BIN/'mcopy.exe','-o','-i',str(image)+'@@%d'%IMAGE_OFFSET,'::images/test.wim',out,cwd=work)
        if hashlib.sha256((work/out).read_bytes()).hexdigest() != original: raise RuntimeError('source WIM changed')
    print('identity-fault-smoke: PASS (actual hot-unplug + GPT clone; non-target partition preserved)', flush=True)
    print('evidence='+str(work), flush=True)


if __name__ == '__main__':
    try: main()
    except Exception as e:
        print('identity-fault-smoke: FAIL '+str(e), flush=True)
        raise SystemExit(1)
