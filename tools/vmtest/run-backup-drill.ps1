# run-backup-drill.ps1 - cold backup (action=backup) rescue-layer drill.
#
# Covers the 2026-12-02 fix-list item "cold backup overwrite":
#   reject        - images/test.wim already exists + backup_overwrite=0:
#                   the rescue layer must refuse, keep the old image
#                   byte-identical, and leave no .zjtmp behind.
#   overwrite     - backup_overwrite=1: old image is replaced by a new WIM,
#                   the captured source content is readable, pagefile.sys is
#                   excluded, and no .zjtmp/.zjold.* leftovers remain.
#   dest-identity - image_part_offset is wrong by 512 bytes: the destination
#                   partition must not be accepted (backup-dest-identity).
#
# Two boots of the same disk (like the swap drill):
#   boot 1 - menu.lst carries zjsetup=4 -> setup-swap.sh mkntfs's sda2 and
#            plants the cold-backup source markers, then powers off.
#   boot 2 - the real backup: action=backup captures sda2 -> sda3 images/test.wim.
#
# Waiting is marker/process based (no fixed multi-minute sleeps): each boot
# stops as soon as its terminal marker appears and qemu exits.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools\vmtest\run-backup-drill.ps1 -Mode overwrite
#
# NOTE: keep this file ASCII-only. PowerShell 5.1 parses .ps1 as ANSI when there
# is no BOM, so CJK comments break the parser.
param(
    [ValidateSet('reject', 'overwrite', 'dest-identity')]
    [string]$Mode = 'overwrite',
    [int]$SetupSecs = 150,
    [int]$BackupSecs = 180
)
$ErrorActionPreference = 'Continue'
$qemu = "D:\Prog\ProgIDE\Qemu\bin\qemu-system-x86_64.exe"
$python = "D:\Prog\ProgIDE\Python\Python313\python.exe"
$mdir = "D:\Prog\ProgIDE\msys64\mingw64\bin\mdir.exe"
$mcopy = "D:\Prog\ProgIDE\msys64\mingw64\bin\mcopy.exe"
$wd = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $wd)
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$img = Join-Path $wd 'base\drill.raw'
$sda3Off = 1606848 * 512
$exe = Join-Path $root 'dist\x64\SeedRecover.exe'
$origWim = Join-Path $wd 'drill-images\test.wim'
$script:fail = 0

function Assert-True([string]$Name, [bool]$Ok) {
    Write-Output ("  {0,-54} {1}" -f $Name, $(if ($Ok) { "PASS" } else { "FAIL" }))
    if (-not $Ok) { $script:fail++ }
}

function Read-LogText([string]$Path) {
    if (-not (Test-Path $Path)) { return '' }
    try {
        $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open,
              [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
        $t = $sr.ReadToEnd()
        $sr.Dispose(); $fs.Dispose()
        return $t
    } catch { return '' }
}

function Start-Boot([string]$Tag) {
    $log = Join-Path $wd ("logs\backup-" + $Mode + "-" + $Tag + "-" + $stamp + ".log")
    New-Item -ItemType Directory -Force (Split-Path -Parent $log) | Out-Null
    $p = Start-Process -FilePath $qemu -WorkingDirectory $wd -ArgumentList @(
        "-accel", "tcg,thread=multi", "-cpu", "max", "-m", "1024",
        "-drive", "file=base/drill.raw,format=raw,if=none,id=drv0",
        "-device", "ide-hd,drive=drv0,serial=QEMU-DRILL-0001",
        "-boot", "c", "-no-reboot", "-nographic"
    ) -RedirectStandardOutput $log -RedirectStandardError ($log + ".err") -PassThru -NoNewWindow
    Write-Host ("[{0}] qemu pid={1} log={2}" -f $Tag, $p.Id, $log)
    return @{ Tag = $Tag; Proc = $p; Log = $log }
}

function Wait-Boot($Boot, [string[]]$Markers, [string[]]$StopMarkers, [int]$Secs) {
    $deadline = (Get-Date).AddSeconds($Secs)
    $done = $false
    while ((Get-Date) -lt $deadline) {
        if ($Boot.Proc.HasExited) { break }
        $text = Read-LogText $Boot.Log
        if ($StopMarkers.Count -gt 0) {
            foreach ($m in $StopMarkers) {
                if ($text.IndexOf($m, [System.StringComparison]::Ordinal) -ge 0) {
                    $done = $true; break
                }
            }
        }
        if (-not $done -and $Markers.Count -gt 0) {
            $all = $true
            foreach ($m in $Markers) {
                if ($text.IndexOf($m, [System.StringComparison]::Ordinal) -lt 0) {
                    $all = $false; break
                }
            }
            if ($all) { $done = $true }
        }
        if ($done) { break }
        Start-Sleep -Milliseconds 250
    }
    if (-not $Boot.Proc.HasExited) {
        if ($done) {
            # Terminal marker reached: setup halts / backup reboots. Give qemu
            # a short grace to exit instead of burning the whole timeout.
            if (-not $Boot.Proc.WaitForExit(20000)) {
                Write-Host ("[{0}] markers seen but qemu did not exit -> killing" -f $Boot.Tag)
                $Boot.Proc.Kill()
            }
        } else {
            Write-Host ("[{0}] timeout -> killing" -f $Boot.Tag)
            $Boot.Proc.Kill()
        }
    }
    if ($Boot.Proc.HasExited) {
        Write-Host ("[{0}] qemu exited code={1}" -f $Boot.Tag, $Boot.Proc.ExitCode)
    }
    return ((Read-LogText $Boot.Log) + "`n" + (Read-LogText ($Boot.Log + '.err')))
}

function Copy-FromImages([string]$Rel, [string]$Out) {
    # mtools treats "D:\..." as a DOS drive spec; copy with a relative leaf
    # name from the destination directory instead.
    $dir = Split-Path -Parent $Out
    $leaf = Split-Path -Leaf $Out
    Push-Location $dir
    try {
        & $mcopy -o -i "${img}@@${sda3Off}" ("::" + $Rel) $leaf 2>&1 | Out-Null
    } finally {
        Pop-Location
    }
    return (Test-Path $Out)
}

# ---- build ----
Write-Output ("[build] mode={0}" -f $Mode)
$env:ZJ_DRILL_BACKUP = $Mode
& $python (Join-Path $wd 'mk-drill.py')
if ($LASTEXITCODE -ne 0) {
    Write-Output "BACKUP DRILL: FAIL (build)"
    exit 1
}

# ---- boot 1: setup (mkntfs sda2 + plant source markers) ----
$b1 = Start-Boot -Tag 'setup'
$t1 = Wait-Boot -Boot $b1 -Markers @(
    'setup mode: running setup-swap.sh (mode=4)',
    'setup done (mode=4): cold backup source on /dev/sda2',
    'setup-swap.sh returned (rc=0)'
) -StopMarkers @(
    'mkntfs failed',
    'setup-swap.sh returned (rc=1)',
    'setup-swap.sh returned (rc=2)'
) -Secs $SetupSecs

Assert-True 'setup boot ran setup-swap.sh mode=4' ($t1 -match [regex]::Escape('setup mode: running setup-swap.sh (mode=4)'))
Assert-True 'source NTFS + markers planted' ($t1 -match [regex]::Escape('setup done (mode=4): cold backup source on /dev/sda2'))
Assert-True 'setup returned rc=0' ($t1 -match [regex]::Escape('setup-swap.sh returned (rc=0)'))
if ($script:fail -ne 0) {
    Write-Output "BACKUP DRILL: FAIL (setup boot)"
    exit 1
}

# ---- boot 2: real cold backup ----
$b2 = Start-Boot -Tag 'backup'
$t2 = Wait-Boot -Boot $b2 -Markers @() -StopMarkers @(
    'cold backup done; rebooting to Windows',
    'cold backup failed; rebooting to Windows',
    'Entering rescue command line'
) -Secs $BackupSecs

Assert-True 'backup action entered' ($t2 -match [regex]::Escape('action=backup: cold image capture'))
Assert-True 'source target uniquely verified' ($t2 -match [regex]::Escape('target dev: /dev/sda2 (unique identity verified)'))
Assert-True 'contract version handshake' ($t2 -match [regex]::Escape('contract_version=1 (ok)'))

$expectedStep = ''
if ($Mode -eq 'overwrite') {
    Assert-True 'backup committed' ($t2 -match [regex]::Escape('backup image committed'))
    Assert-True 'backup script rc=0' ($t2 -match [regex]::Escape('backup script returned (rc=0)'))
    Assert-True 'init reports cold backup done' ($t2 -match [regex]::Escape('cold backup done; rebooting to Windows'))
    Assert-True 'success result emitted' ($t2 -match [regex]::Escape('RESULT: restore finished ok (rc=0)'))
    Assert-True 'no failure step in console' ($t2 -notmatch 'STEP=backup-')
    Assert-True 'no capture error' ($t2 -notmatch [regex]::Escape('ERROR: wimlib capture failed'))
} elseif ($Mode -eq 'reject') {
    $expectedStep = 'backup-target-exists'
    Assert-True 'overwrite refused' ($t2 -match [regex]::Escape('ERROR: destination image already exists (not approved for overwrite)'))
    Assert-True 'backup script rc=1' ($t2 -match [regex]::Escape('backup script returned (rc=1)'))
    Assert-True 'init reports cold backup failed' ($t2 -match [regex]::Escape('cold backup failed; rebooting to Windows'))
    Assert-True 'no commit claim' ($t2 -notmatch [regex]::Escape('backup image committed'))
} else {
    $expectedStep = 'backup-dest-identity'
    Assert-True 'destination identity rejected' ($t2 -match [regex]::Escape('ERROR: destination partition not uniquely identified'))
    Assert-True 'backup script rc=1' ($t2 -match [regex]::Escape('backup script returned (rc=1)'))
    Assert-True 'init reports cold backup failed' ($t2 -match [regex]::Escape('cold backup failed; rebooting to Windows'))
    Assert-True 'no commit claim' ($t2 -notmatch [regex]::Escape('backup image committed'))
}

# ---- host-side checks on the destination FAT32 partition (sda3) ----
$images = & $mdir -i "${img}@@${sda3Off}" ::/images 2>&1 | Out-String
Assert-True 'images/ listing readable' ($LASTEXITCODE -eq 0)
Assert-True 'no .zjtmp leftover' ($images -notmatch 'zjtmp')
Assert-True 'no .zjold leftover' ($images -notmatch 'zjold')

$oldHash = (Get-FileHash $origWim -Algorithm SHA256).Hash
$outWim = Join-Path $wd ("logs\backup-captured-" + $Mode + "-" + $stamp + ".wim")
$copied = Copy-FromImages '/images/test.wim' $outWim
Assert-True 'destination image present' $copied

if ($copied) {
    $newHash = (Get-FileHash $outWim -Algorithm SHA256).Hash
    if ($Mode -eq 'overwrite') {
        Assert-True 'old image replaced (hash changed)' ($newHash -ne $oldHash)
        $info = & $exe images --file $outWim 2>&1 | Out-String
        Assert-True 'captured WIM readable (name DRILL-BACKUP)' ($info -match 'DRILL-BACKUP')
        $xdir = Join-Path $wd ("logs\backup-extract-" + $Mode + "-" + $stamp)
        if (Test-Path $xdir) { Remove-Item $xdir -Recurse -Force }
        & $exe extract --file $outWim --all --dest $xdir --index 1 2>&1 | Out-Null
        $kernel = Join-Path $xdir 'Windows\System32\ntoskrnl.exe'
        Assert-True 'captured source content' ((Test-Path $kernel) -and ((Get-Content $kernel -Raw).Trim() -eq 'BACKUP_KERNEL'))
        Assert-True 'captured user file' (Test-Path (Join-Path $xdir 'Users\TestUser\Documents\note.txt'))
        Assert-True 'pagefile.sys excluded' (-not (Test-Path (Join-Path $xdir 'pagefile.sys')))
    } else {
        Assert-True 'old image unchanged (same hash)' ($newHash -eq $oldHash)
    }
}

if ($expectedStep) {
    # The 2GB drill has no >=2GiB spare partition, so bb_home_drop cannot write
    # the SeedRecover-status.txt receipt (by design it never writes into the
    # target/image partitions). The failure step is asserted from the console
    # markers instead; the exit trap prints it in the recover-decision line.
    Assert-True ("console step={0}" -f $expectedStep) ($t2 -match ('STEP=' + [regex]::Escape($expectedStep)))
}

Write-Output "== SR/ZJ lines (tail) =="
@($t2 -split "`n") | Select-String -Pattern 'SR:|ZJ:|backup|BACKUP|step=|ERROR' |
    ForEach-Object { $_.Line } | Select-Object -Last 40

if ($script:fail -eq 0) {
    Write-Output ("BACKUP DRILL ({0}): PASS" -f $Mode)
    exit 0
}
Write-Output ("BACKUP DRILL ({0}): FAIL ({1} checks)" -f $Mode, $script:fail)
exit 1
