# -*- coding: utf-8 -*-
"""win7_cold_backup.py - StageColdBackup in the Win7 x86 guest (test-only).

Inheritable copy of the 2026-12-09 bench driver.  It boots the Win7 x86
fixture, copies the x86 cold probe + product payload to C:\\zj65, calls the
production StageColdBackup for the running C:, reboots into the rescue layer,
and watches the resets.  The resulting cold.wim is verified from the
ZJBACKUP VHD afterwards.

Build the probe first (see README); override ZJ_BENCH / ZJ_BENCH_WIN7 /
ZJ_RUNS when the bench is elsewhere.
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
BENCH = os.environ.get('ZJ_BENCH', os.path.join(ROOT, 'temp', 'bench', 'esd-e2e'))
BENCH_WIN7 = os.environ.get('ZJ_BENCH_WIN7',
                            os.path.join(ROOT, 'temp', 'bench', 'win7-e2e'))
sys.path.insert(0, BENCH)
os.environ.setdefault('ZJ_RUNS', os.path.join(BENCH_WIN7, 'runs'))
import esd_run as H  # noqa: E402

GUEST = os.path.join(BENCH_WIN7, 'fixtures', 'win7-x86.qcow2')
BACKUP_TEMPLATE = os.path.join(BENCH_WIN7, 'fixtures', 'backup-template.vhd')
PROBE = os.path.join(ROOT, 'build', 'cold_stage_probe_x86.exe')
NAME = 'win7-cold-backup-x86'

RAW = r'''set BK=
for %%d in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do vol %%d: 2>nul | findstr /i /c:"ZJBACKUP" >nul && set BK=%%d
echo backup-volume=%BK%: >> %DATA%\cold-steps.txt
if not defined BK ( echo no backup volume & shutdown /s /t 5 & exit /b 9 )
if exist "%DATA%\zj" xcopy /e /i /y "%DATA%\zj" C:\zj65 >nul
copy /y "%DATA%\cold_stage_probe_x86.exe" C:\zj65\ >nul
set PATH=C:\zj65;C:\zj65\x64;%PATH%
C:\zj65\cold_stage_probe_x86.exe %BK%:\cold.wim > %DATA%\cold-probe.txt 2>&1
set RC=%ERRORLEVEL%
echo RC=%RC% >> %DATA%\cold-probe.txt
if not "%RC%"=="0" ( echo stage failed & shutdown /s /t 8 & exit /b %RC% )
echo stage ok reboot >> %DATA%\cold-steps.txt
shutdown /r /t 8
exit /b 0
'''


def backup_summary(path):
    out = {}
    if not os.path.exists(path):
        return out
    letter = H.mount_vhd(path)
    try:
        p = os.path.join(letter, 'cold.wim')
        out['cold.wim'] = os.path.getsize(p) if os.path.exists(p) else None
    finally:
        H.dismount_vhd(path)
    return out


def main():
    run = os.path.join(H.RUNS, NAME)
    if os.path.exists(run):
        shutil.rmtree(run)
    os.makedirs(os.path.join(run, 'shots'), exist_ok=True)
    os.makedirs(os.path.join(run, 'logs'), exist_ok=True)
    if not os.path.exists(GUEST):
        raise SystemExit('missing guest: ' + GUEST)
    if not os.path.exists(PROBE):
        raise SystemExit('missing x86 probe: ' + PROBE)
    overlay = os.path.join(run, 'guest.qcow2')
    subprocess.run([H.QIMG, 'create', '-f', 'qcow2', '-b', GUEST,
                    '-F', 'qcow2', overlay], check=True,
                   stdout=subprocess.DEVNULL)
    backup = os.path.join(run, 'backup.vhd')
    shutil.copyfile(BACKUP_TEMPLATE, backup)

    letter = H.mount_vhd(H.DATA_VHD)
    try:
        for f in ('cold-steps.txt', 'cold-probe.txt', 'scenario.cmd',
                  'scenario.done', 'scenario.running', 'run-log.txt'):
            p = os.path.join(letter, f)
            if os.path.exists(p):
                os.remove(p)
        shutil.copyfile(PROBE, os.path.join(letter, 'cold_stage_probe_x86.exe'))
        with open(os.path.join(letter, 'scenario.cmd'), 'w', newline='\r\n',
                  encoding='ascii') as f:
            f.write(RAW)
        with open(os.path.join(letter, 'zj-data.tag'), 'w',
                  encoding='ascii') as f:
            f.write('win7-cold\n')
    finally:
        H.dismount_vhd(H.DATA_VHD)

    spec = dict(name=NAME, target='none', raw=RAW, max_min=45,
                post_reset2_min=15, shot_sec=30, vga='cirrus', mem=2048,
                _run=run, _guest=overlay, _target=None,
                _data=H.DATA_VHD, _backup=backup)
    t0 = time.time()
    H.log('=== %s ===' % NAME)
    spec['timeline'] = H.run_scenario(spec)
    res = H.collect(spec)
    res['backups'] = backup_summary(backup)
    res['minutes'] = round((time.time() - t0) / 60.0, 1)
    res['accel'] = H.ACCEL
    res['status'] = 'done'
    p = os.path.join(BENCH_WIN7, 'win7-cold-backup-results.json')
    allres = []
    if os.path.exists(p):
        try:
            allres = json.load(open(p, encoding='utf-8'))
        except Exception:
            allres = []
    allres = [r for r in allres if r.get('name') != NAME] + [res]
    with open(p, 'w', encoding='utf-8') as f:
        json.dump(allres, f, indent=2, ensure_ascii=False)
    H.log('=== %s done in %.1f min' % (NAME, res['minutes']))
    return res


if __name__ == '__main__':
    main()
