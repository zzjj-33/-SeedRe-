# -*- coding: utf-8 -*-
"""menu-drill.py - QEMU boot-menu regression drill (1.0.1.60).

Boots tools/vmtest/base/drill.raw with a resident-menu contract
(menu_entry=1) and drives the *VT keyboard* through the QEMU monitor
(sendkey), i.e. the same path a BIOS/UEFI machine uses:

  timeout  no key -> 15s countdown -> default image restore
  press2   press 2 -> scan nested dirs, list capped at 12, current-default
           mark, invalid number retry, numbered selection -> restore that
           image (verified from the ESP blackbox log)
  back     press 2 -> invalid -> Enter back -> 3 reboot; no restore started

Evidence goes to temp/evidence/menu-drill-<stamp>/:
  <scenario>.log       serial console (vgacon -> English fallback)
  <scenario>.vga.txt   decoded VGA text screen (0xB8000)
  <scenario>.esp.log   SeedRecover-last.log copied from the drill ESP
  summary.txt          PASS/FAIL lines
  result.json          machine-readable result

Usage:
  D:\\Prog\\ProgIDE\\Python\\Python313\\python.exe tools\\vmtest\\menu-drill.py
  ... menu-drill.py timeout
  ... menu-drill.py press2
  ... menu-drill.py back

The disk is rebuilt before every scenario (mk-drill.py), so a restore in one
scenario cannot leak into the next one.
"""
import json
import os
import re
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
QEMU = r'D:\Prog\ProgIDE\Qemu\bin\qemu-system-x86_64.exe'
MDIR = r'D:\Prog\ProgIDE\msys64\mingw64\bin\mdir.exe'
MTYPE = r'D:\Prog\ProgIDE\msys64\mingw64\bin\mtype.exe'
PY = sys.executable
IMG = os.path.join(HERE, 'base', 'drill.raw')
# TCG on this host needs ~100s to reach the menu; WHPX reaches it in ~10s.
# Keep the override so the drill still runs on hosts without WHPX.
ACCEL = os.environ.get('ZJ_MENU_ACCEL', 'whpx').strip() or 'whpx'
BOOT_TIMEOUT = int(os.environ.get('ZJ_MENU_BOOT_TIMEOUT', '240'))
RESTORE_TIMEOUT = int(os.environ.get('ZJ_MENU_RESTORE_TIMEOUT', '300'))
SDA1_OFF = 2048 * 512
SDA3_OFF = 1606848 * 512
STAMP = time.strftime('%Y%m%d-%H%M%S')
EVID = os.path.join(ROOT, 'temp', 'evidence', 'menu-drill-' + STAMP)

MENU_MARK = '==== SeedRecover recovery menu ===='
DEFAULT_IMG = 'images/00-default.wim'
DEEP_IMG = 'backup/2026/deep.wim'

checks = []
ACTIVE_QEMU = None


def check(name, ok, detail=''):
    ok = bool(ok)
    checks.append({'name': name, 'ok': ok, 'detail': detail})
    print(('  PASS ' if ok else '  FAIL ') + name + (('  [' + detail + ']') if detail else ''))
    return ok


def read_text(path):
    try:
        with open(path, 'rb') as f:
            return f.read().decode('utf-8', 'replace')
    except FileNotFoundError:
        return ''


def wait_for(path, needles, timeout, start=0, label=''):
    """Wait until every needle appears in path[start:]; return full text."""
    if isinstance(needles, str):
        needles = [needles]
    t0 = time.time()
    while time.time() - t0 < timeout:
        txt = read_text(path)
        tail = txt[start:]
        if all(n in tail for n in needles):
            return txt
        time.sleep(0.2)
    raise TimeoutError('timeout waiting for %s (%s)' %
                       (label or needles, os.path.basename(path)))


def wait_count(path, needle, count, timeout, label=''):
    """Wait until path holds at least `count` occurrences of needle."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        txt = read_text(path)
        if txt.count(needle) >= count:
            return txt
        time.sleep(0.2)
    raise TimeoutError('timeout waiting for %s x%d (%s)' %
                       (label or needle, count, os.path.basename(path)))


def wait_exit(proc, timeout):
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=10)
        return None


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Monitor:
    def __init__(self, port, timeout=15):
        deadline = time.time() + timeout
        self.s = None
        while time.time() < deadline:
            try:
                self.s = socket.create_connection(('127.0.0.1', port), timeout=2)
                break
            except OSError:
                time.sleep(0.2)
        if self.s is None:
            raise RuntimeError('QEMU monitor did not accept on port %d' % port)
        self.s.settimeout(5)
        self.buf = b''
        self._read_prompt()

    def _read_prompt(self):
        deadline = time.time() + 5
        while time.time() < deadline:
            if self.buf.endswith(b'(qemu) '):
                break
            try:
                chunk = self.s.recv(4096)
            except socket.timeout:
                break
            if not chunk:
                break
            self.buf += chunk
        out = self.buf
        self.buf = b''
        return out

    def cmd(self, text):
        self.s.sendall((text + '\n').encode('ascii'))
        return self._read_prompt()

    def key(self, name, delay=0.12):
        self.cmd('sendkey ' + name)
        time.sleep(delay)

    def keys(self, text):
        for ch in text:
            if ch.isdigit():
                self.key(ch)
            elif ch == '\n':
                self.key('ret')
            elif ch == ' ':
                self.key('spc')
            else:
                raise ValueError('unsupported key: %r' % ch)

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


def build(wait=None, console='serial'):
    env = os.environ.copy()
    for k in ('ZJ_DRILL_BACKUP', 'ZJ_DRILL_UNDO', 'ZJ_DRILL_UNDORESUME',
              'ZJ_DRILL_AUTORECOVER', 'ZJ_DRILL_REPARSE', 'ZJ_DRILL_EFS',
              'ZJ_DRILL_ENC', 'ZJ_DRILL_ENGINE', 'ZJ_DRILL_BULK'):
        env.pop(k, None)
    env['ZJ_DRILL_MENU'] = '1'
    env['ZJ_DRILL_MENU_IMAGES'] = '12'
    env['ZJ_DRILL_MENU_CONSOLE'] = console
    if wait:
        env['ZJ_DRILL_MENU_WAIT'] = str(wait)
    else:
        env.pop('ZJ_DRILL_MENU_WAIT', None)
    print('[build] menu wait=%s images=12 console=%s' %
          (wait or 'default(15)', console))
    r = subprocess.run([PY, os.path.join(HERE, 'mk-drill.py')],
                       cwd=HERE, env=env)
    if r.returncode != 0:
        raise SystemExit('mk-drill.py failed rc=%d' % r.returncode)


def start_qemu(logpath, accel=None):
    port = free_port()
    errpath = logpath + '.err'
    accel = accel or ACCEL
    args = [
        QEMU, '-accel', accel, '-cpu', 'max', '-m', '1024',
        '-drive', 'file=base/drill.raw,format=raw,if=none,id=drv0',
        '-device', 'ide-hd,drive=drv0,serial=QEMU-DRILL-0001',
        '-boot', 'c', '-no-reboot', '-vga', 'std', '-display', 'none',
        '-serial', 'file:' + logpath.replace('\\', '/'),
        '-monitor', 'tcp:127.0.0.1:%d,server,nowait' % port,
    ]
    err = open(errpath, 'wb')
    p = subprocess.Popen(args, cwd=HERE, stdout=err, stderr=subprocess.STDOUT)
    global ACTIVE_QEMU
    ACTIVE_QEMU = (p, err, logpath, port, args)
    return p, err, port


def dump_vga(mon, path=None):
    # memsave/pmemsave only read guest RAM; the VGA text buffer is MMIO.
    # `xp` goes through the physical address space, so it sees 0xB8000.
    # vgacon scrolls by moving the CRTC start address inside the 32 KiB text
    # buffer, so the visible screen is not always at 0xB8000: read the whole
    # buffer and let callers search it (menu lines stay contiguous).
    resp = mon.cmd('xp /16000hx 0xb8000').decode('ascii', 'replace')
    words = []
    for line in resp.splitlines():
        m = re.match(r'^[0-9a-fA-F]{8}:\s+(.*)$', line)
        if not m:
            continue
        for tok in m.group(1).split():
            if tok.startswith('0x'):
                try:
                    words.append(int(tok, 16))
                except ValueError:
                    pass
    if len(words) < 16000:
        print('[warn] xp returned %d/16000 words' % len(words))
        return ''
    chars = bytes(w & 0xff for w in words[:16000])
    rows = []
    for r in range(200):
        line = chars[r * 80:(r + 1) * 80].decode('latin-1').rstrip()
        # GRUB/SeaBIOS draw box characters; keep the evidence file ASCII so a
        # GBK console can print it without UnicodeEncodeError.
        rows.append(''.join(c if 32 <= ord(c) < 127 else '.' for c in line))
    text = '\n'.join(rows)
    if path:
        with open(path + '.txt', 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    return text


def wait_vga(mon, needles, timeout, label=''):
    if isinstance(needles, str):
        needles = [needles]
    t0 = time.time()
    last = ''
    while time.time() - t0 < timeout:
        last = dump_vga(mon)
        if all(n in last for n in needles):
            return last
        time.sleep(0.5)
    raise TimeoutError('timeout waiting for VGA %s; last screen:\n%s' %
                       (label or needles, last))


def wait_vga_count(mon, needle, count, timeout, label=''):
    """Wait until the 32 KiB ring buffer holds `count` copies of needle.

    The buffer keeps old screens, so "the menu is painted again" is a count,
    not a substring test.
    """
    t0 = time.time()
    last = ''
    while time.time() - t0 < timeout:
        last = dump_vga(mon)
        if last.count(needle) >= count:
            return last
        time.sleep(0.5)
    raise TimeoutError('timeout waiting for VGA %r x%d (%s)' %
                       (needle, count, label))


def read_esp_log():
    """Copy SeedRecover-last.log from the drill ESP; return (text, rel)."""
    for rel in ('::/EFI/SeedRecover/logs/SeedRecover-last.log',
                '::/SeedRecover-last.log'):
        r = subprocess.run([MTYPE, '-i', IMG + '@@%d' % SDA1_OFF, rel],
                           capture_output=True)
        if r.returncode == 0 and r.stdout:
            return r.stdout.decode('utf-8', 'replace'), rel
    listing = subprocess.run([MDIR, '-i', IMG + '@@%d' % SDA1_OFF, '::/'],
                             capture_output=True)
    return '', listing.stdout.decode('utf-8', 'replace')


def boot_to_menu(scenario):
    log = os.path.join(EVID, scenario + '.log')
    if os.path.exists(log):
        os.remove(log)
    p, err, port = start_qemu(log)
    txt = wait_for(log, MENU_MARK, BOOT_TIMEOUT, label='menu marker')
    mon = Monitor(port)
    return p, err, mon, log, txt


def finish(scenario, p, err, mon, log, extra):
    rc = wait_exit(p, 120)
    err.close()
    mon.close()
    txt = read_text(log)
    with open(os.path.join(EVID, scenario + '.serial.txt'), 'w',
              encoding='utf-8', newline='\n') as f:
        f.write(txt)
    esp, rel = read_esp_log()
    with open(os.path.join(EVID, scenario + '.esp.log'), 'w',
              encoding='utf-8', newline='\n') as f:
        f.write(esp if esp else rel)
    if rc is None:
        check('qemu exited', False, 'timeout')
    else:
        check('qemu exited', True, 'rc=%d' % rc)
    return txt, esp, rel, rc


def scenario_timeout():
    print('== scenario timeout: no key -> 15s default restore ==')
    build(wait=None)
    p, err, mon, log, txt = boot_to_menu('timeout')
    t_menu = time.time()
    txt = wait_for(log, 'menu input: key=<timeout/enter> wait=15s', 90,
                   label='15s timeout line')
    elapsed = time.time() - t_menu
    check('default countdown is 15s', 14.0 <= elapsed <= 24.0,
          '%.1fs from menu paint' % elapsed)
    check('menu reports wait=15s', 'wait=15s' in txt)
    txt = wait_for(log, 'run restore: target=/dev/sda2', 90,
                   label='default restore start')
    check('no key -> default restore starts', 'run restore:' in txt)
    txt = wait_for(log, 'RESTORE DONE: /dev/sda2', RESTORE_TIMEOUT, label='restore done')
    check('default restore finished', 'RESTORE DONE: /dev/sda2' in txt)
    txt, esp, rel, rc = finish('timeout', p, err, mon, log, '')
    check('default image path used', DEFAULT_IMG.replace('/', '\\') in esp or
          DEFAULT_IMG in esp or DEFAULT_IMG in txt, rel)
    check('blackbox log saved on ESP', bool(esp), rel)


def scenario_press2():
    print('== scenario press2: scan/list/invalid/numbered restore ==')
    build(wait=30)
    p, err, mon, log, txt = boot_to_menu('press2')
    mon.keys('2\n')
    txt = wait_for(log, 'Scanning local partitions', 120,
                   label='scan start')
    txt = wait_for(log, ['Enter a number then press Enter'], 180,
                   label='image list')
    block = txt.split('Scanning local partitions', 1)[1]
    block = block.split('Enter a number then press Enter', 1)[0]
    check('nested directory image listed', DEEP_IMG in block)
    check('default image listed', DEFAULT_IMG in block)
    entries = re.findall(r'(?m)^SR:\s+(\d+)\)\s', block)
    check('list capped at 12 entries', len(entries) == 12,
          'entries=%d' % len(entries))
    check('list says first 12 only', 'first 12 only' in block)
    mon.keys('99\n')
    txt = wait_for(log, 'Invalid choice: 99; try again', 60,
                   label='invalid number retry')
    check('invalid number stays in picker', 'Invalid choice: 99' in txt)
    m = re.search(r'(?m)^SR:\s+(\d+)\)\s+' + re.escape(DEEP_IMG), block)
    idx = m.group(1) if m else '1'
    print('[info] selecting nested image by index %s' % idx)
    mon.keys(idx + '\n')
    txt = wait_for(log, ['Selected other image:', DEEP_IMG], 90,
                   label='selection confirmed')
    check('numbered selection accepted', 'Selected other image:' in txt)
    txt = wait_for(log, 'run restore: target=/dev/sda2', 90,
                   label='selected restore start')
    check('selected image restore starts', 'run restore:' in txt)
    txt = wait_for(log, 'RESTORE DONE: /dev/sda2', RESTORE_TIMEOUT, label='restore done')
    check('selected image restore finished', 'RESTORE DONE: /dev/sda2' in txt)
    txt, esp, rel, rc = finish('press2', p, err, mon, log, '')
    check('restore used the selected image', 'deep.wim' in esp, rel)
    check('raw current-default marker logged', '(当前默认)' in esp)


def scenario_back():
    print('== scenario back: invalid -> Enter back -> 3 reboot ==')
    build(wait=30)
    p, err, mon, log, txt = boot_to_menu('back')
    mon.keys('2\n')
    txt = wait_for(log, 'Enter a number then press Enter', 180,
                   label='image list')
    mon.keys('99\n')
    txt = wait_for(log, 'Invalid choice: 99; try again', 60,
                   label='invalid number retry')
    check('invalid number stays in picker', 'Invalid choice: 99' in txt)
    mon.keys('\n')
    txt = wait_for(log, 'Back to recovery menu', 60, label='back to menu')
    check('empty Enter returns to menu', 'Back to recovery menu' in txt)
    # The serial log can deliver "Back to recovery menu..." and the repainted
    # banner in one chunk, so a byte offset is racy: count banners instead.
    txt = wait_count(log, MENU_MARK, 2, 90, 'second menu paint')
    check('menu painted again after back', txt.count(MENU_MARK) >= 2)
    mon.keys('3\n')
    txt = wait_for(log, 'Rebooting to Windows', 30, label='reboot choice')
    check('3 reboots to Windows', 'Rebooting to Windows' in txt)
    time.sleep(1.0)
    txt, esp, rel, rc = finish('back', p, err, mon, log, '')
    check('no restore started on back/reboot', 'run restore: target=' not in txt)
    check('no RESTORE DONE on back/reboot', 'RESTORE DONE' not in txt)


def scenario_vt():
    print('== scenario vt: VGA-only menu render + keyboard ==')
    build(wait=30, console='vt')
    log = os.path.join(EVID, 'vt.log')
    if os.path.exists(log):
        os.remove(log)
    p, err, port = start_qemu(log)
    mon = Monitor(port)
    vga = wait_vga(mon, [MENU_MARK, 'Starts in 30s', 'Press 2'], BOOT_TIMEOUT,
                   'vt menu')
    with open(os.path.join(EVID, 'vt-menu.vga.txt'), 'w',
              encoding='utf-8', newline='\n') as f:
        f.write(vga)
    check('VT menu visible on VGA', MENU_MARK in vga)
    check('VT menu shows countdown', 'Starts in 30s' in vga)
    check('VT menu shows key hints', 'Press 2' in vga and 'reboot to Windows' in vga)
    mon.keys('2\n')
    vga = wait_vga(mon, [DEEP_IMG, 'first 12 only'], 180, 'vt image list')
    with open(os.path.join(EVID, 'vt-list.vga.txt'), 'w',
              encoding='utf-8', newline='\n') as f:
        f.write(vga)
    check('VT list shows nested image', DEEP_IMG in vga)
    check('VT list shows default image', DEFAULT_IMG in vga)
    check('VT list shows 12-cap hint', 'first 12 only' in vga)
    mon.keys('99\n')
    vga = wait_vga(mon, 'Invalid choice: 99', 60, 'vt invalid')
    check('VT invalid number retry', 'Invalid choice: 99' in vga)
    mon.keys('\n')
    vga = wait_vga(mon, 'Back to recovery menu', 60, 'vt back')
    check('VT empty Enter returns to menu', 'Back to recovery menu' in vga)
    wait_vga_count(mon, MENU_MARK, 2, 60, 'vt second menu')
    mon.keys('3\n')
    vga = wait_vga(mon, 'Rebooting to Windows', 30, 'vt reboot')
    check('VT 3 reboots to Windows', 'Rebooting to Windows' in vga)
    time.sleep(1.0)
    rc = wait_exit(p, 120)
    err.close()
    mon.close()
    check('vt qemu exited', rc is not None, 'rc=%s' % rc)
    # Mounting NTFS read-write flips the volume dirty flag in the boot sector,
    # so a byte-for-byte compare of the partition head is not meaningful.
    # "No restore started" is what matters: the blackbox log (written only
    # after a restore run) must not exist / must not contain a restore line.
    esp, rel = read_esp_log()
    check('vt did not start a restore', 'run restore' not in esp and
          'RESTORE DONE' not in esp, rel)


SCENARIOS = {
    'timeout': scenario_timeout,
    'press2': scenario_press2,
    'back': scenario_back,
    'vt': scenario_vt,
}


def main():
    os.makedirs(EVID, exist_ok=True)
    names = sys.argv[1:] or list(SCENARIOS)
    for n in names:
        if n not in SCENARIOS:
            print('unknown scenario %s (timeout|press2|back|vt)' % n)
            return 2
        try:
            SCENARIOS[n]()
        except Exception:
            if ACTIVE_QEMU is not None:
                p, err, logpath, port, args = ACTIVE_QEMU
                err.flush()
                print('[diag] qemu poll=%r port=%d log=%s' %
                      (p.poll(), port, logpath))
                try:
                    with open(logpath + '.err', 'rb') as f:
                        blob = f.read()
                    print('[diag] qemu stderr (%d bytes): %s' %
                          (len(blob), blob.decode('utf-8', 'replace')[-1500:]))
                except OSError as e:
                    print('[diag] stderr read failed: %s' % e)
                if p.poll() is None:
                    p.kill()
                    p.wait(timeout=10)
            raise
    failed = [c for c in checks if not c['ok']]
    with open(os.path.join(EVID, 'summary.txt'), 'w',
              encoding='utf-8', newline='\n') as f:
        f.write('menu drill %s\n' % STAMP)
        for c in checks:
            f.write('%s  %s%s\n' % ('PASS' if c['ok'] else 'FAIL', c['name'],
                                    ('  [' + c['detail'] + ']') if c['detail'] else ''))
        f.write('\n%d checks, %d failed\n' % (len(checks), len(failed)))
    with open(os.path.join(EVID, 'result.json'), 'w',
              encoding='utf-8', newline='\n') as f:
        json.dump({'stamp': STAMP, 'checks': checks,
                   'passed': len(checks) - len(failed),
                   'failed': len(failed)}, f, ensure_ascii=False, indent=2)
    print('\n%d checks, %d failed; evidence: %s' %
          (len(checks), len(failed), EVID))
    return 0 if not failed else 1


if __name__ == '__main__':
    sys.exit(main())
