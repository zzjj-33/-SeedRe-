# -*- coding: utf-8 -*-
"""cold_probe.py - exercise production StageColdBackup in the Win10 guest.

The probe is a test-only x64 binary calling seedrecover::StageColdBackup for the
running system partition, then ExitWindowsEx. The rescue layer performs the
offline backup and returns Windows.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
BENCH = os.environ.get('ZJ_BENCH') or os.path.join(REPO, 'temp', 'bench', 'esd-e2e')
sys.path.insert(0, BENCH)
if not os.environ.get('ZJ_RUNS'):
    os.environ['ZJ_RUNS'] = os.path.join(REPO, 'temp', 'bench', 'win7-e2e', 'runs')
import esd_run as H  # noqa: E402

RAW = r'''set BK=
for %%d in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do vol %%d: 2>nul | findstr /i /c:"ZJBACKUP" >nul && set BK=%%d
echo backup-volume=%BK%: >> %DATA%\steps.txt
if not defined BK ( echo no backup volume & shutdown /s /t 5 & exit /b 9 )
if exist "%DATA%\zj" xcopy /e /i /y "%DATA%\zj" C:\zj65 >nul
copy /y "%DATA%\cold_stage_probe.exe" C:\zj65\ >nul
set PATH=C:\zj65;C:\zj65\x64;%PATH%
C:\zj65\cold_stage_probe.exe %BK%:\cold.wim > %DATA%\cold-probe.txt 2>&1
set RC=%ERRORLEVEL%
echo RC=%RC% >> %DATA%\cold-probe.txt
if not "%RC%"=="0" ( echo stage failed & shutdown /s /t 8 & exit /b %RC% )
if "%RC%"=="0" ( echo stage ok reboot & shutdown /r /t 8 )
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
        for name in ('SeedRecover-status.txt', 'run-log.txt'):
            q = os.path.join(letter, name)
            if os.path.exists(q):
                with open(q, 'r', encoding='utf-8', errors='replace') as f:
                    out[name] = f.read()[:4000]
    finally:
        H.dismount_vhd(path)
    return out


def run_one():
    spec = dict(
        name='win10-cold-probe', target='none', backup=True,
        raw=RAW, max_min=45, post_reset2_min=15, shot_sec=30,
        expect='cold-ok')
    reuse = os.path.join(H.RUNS, 'win10-backup', 'backup.vhd')
    if not os.path.exists(reuse):
        raise SystemExit('backup VHD missing: ' + reuse)
    spec['backup_reuse'] = reuse
    spec.setdefault('extra', [])
    t0 = time.time()
    H.log('=== win10-cold-probe ===')
    H.prepare(spec)
    spec['timeline'] = H.run_scenario(spec)
    res = H.collect(spec)
    res['backups'] = backup_summary(reuse)
    res['expect'] = spec['expect']
    res['minutes'] = round((time.time() - t0) / 60.0, 1)
    res['accel'] = H.ACCEL
    res['status'] = 'done'
    p = os.path.join(HERE, 'cold-probe-results.json')
    allres = []
    if os.path.exists(p):
        try:
            allres = json.load(open(p, encoding='utf-8'))
        except Exception:
            allres = []
    allres = [r for r in allres if r.get('name') != res['name']] + [res]
    with open(p, 'w', encoding='utf-8') as f:
        json.dump(allres, f, indent=2, ensure_ascii=False)
    H.log('=== win10-cold-probe done in %.1f min' % res['minutes'])
    return res


if __name__ == '__main__':
    run_one()
