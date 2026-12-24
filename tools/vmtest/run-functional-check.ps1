# run-functional-check.ps1 - one command for the automated functional gate.
#
# Runs, in order:
#   1. make check (unit/integration + skin/shell/docs gates)
#   2. runtime UI check against dist\x64\SeedRecoverUI.exe (fresh source build)
#   3. runtime UI check against dist\SeedRecover-Portable.exe (packaged GUI)
#   4. QEMU normal restore drill
#   5. QEMU cold-backup drill: overwrite / reject / dest-identity
#
# Every step writes a log under temp/evidence/functional-check-<stamp>/.
# The script continues after a failed step so the summary shows all failures;
# exit code 0 only when every step passed.
#
# ASCII-only for PowerShell 5.1 ANSI parsing.
param(
    [switch]$SkipCheck,
    [switch]$SkipUi,
    [switch]$SkipQemu,
    [string]$GuiExe = '',
    [string]$PortableExe = ''
)

$ErrorActionPreference = 'Continue'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $scriptDir)
$ide = 'D:\Prog\ProgIDE'
$python = Join-Path $ide 'Python\Python313\python.exe'
$make = Join-Path $ide 'mingw64\bin\mingw32-make.exe'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $root ("temp\evidence\functional-check-" + $stamp)
New-Item -ItemType Directory -Force -Path $out | Out-Null
$env:PATH = "$ide\mingw64\bin;$ide\msys64\usr\bin;$ide\Python\Python313;$env:PATH"

if (-not $GuiExe) { $GuiExe = Join-Path $root 'dist\x64\SeedRecoverUI.exe' }
if (-not $PortableExe) { $PortableExe = Join-Path $root 'dist\SeedRecover-Portable.exe' }

$results = New-Object System.Collections.Generic.List[string]
$fail = 0

function Invoke-Step([string]$Name, [scriptblock]$Body, [string]$Log) {
    Write-Output ("===== {0} =====" -f $Name)
    $rc = 0
    try {
        & $Body 2>&1 | Tee-Object -FilePath $Log
        $rc = $LASTEXITCODE
        if ($null -eq $rc) { $rc = 0 }
    } catch {
        Write-Output ("ERROR: {0}" -f $_.Exception.Message)
        $rc = 1
    }
    if ($rc -eq 0) {
        Write-Output ("{0}: PASS" -f $Name)
        $script:results.Add(("{0}: PASS" -f $Name))
    } else {
        Write-Output ("{0}: FAIL (rc={1})" -f $Name, $rc)
        $script:results.Add(("{0}: FAIL (rc={1})" -f $Name, $rc))
        $script:fail++
    }
}

if (-not $SkipCheck) {
    Invoke-Step 'make check' {
        & $make SHELL=C:/Windows/System32/cmd.exe check
    } (Join-Path $out 'make-check.log')
}

if (-not $SkipUi) {
    Invoke-Step 'runtime UI (source build)' {
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'run-ui-check.ps1') `
            -Exe $GuiExe -OutDir (Join-Path $out 'ui-source')
    } (Join-Path $out 'ui-source.log')

    Invoke-Step 'runtime UI (packaged portable)' {
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'run-ui-check.ps1') `
            -Exe $PortableExe -OutDir (Join-Path $out 'ui-package')
    } (Join-Path $out 'ui-package.log')
}

if (-not $SkipQemu) {
    Invoke-Step 'QEMU normal restore drill' {
        & $python (Join-Path $scriptDir 'mk-drill.py')
        if ($LASTEXITCODE -ne 0) { throw 'mk-drill failed' }
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'run-drill.ps1') -Secs 220
    } (Join-Path $out 'qemu-restore.log')

    foreach ($mode in @('overwrite', 'reject', 'dest-identity')) {
        $m = $mode
        Invoke-Step ("QEMU cold backup drill: " + $m) {
            & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $scriptDir 'run-backup-drill.ps1') -Mode $m
        } (Join-Path $out ("qemu-backup-" + $m + ".log"))
    }

    # Leave base/drill.raw in the normal restore layout for later manual runs.
    Invoke-Step 'QEMU rebuild default drill' {
        & $python (Join-Path $scriptDir 'mk-drill.py')
    } (Join-Path $out 'qemu-rebuild.log')
}

$summary = @(
    ("root={0}" -f $root),
    ("stamp={0}" -f $stamp)
) + $results + @(("failures={0}" -f $fail))
$summary | Set-Content -Path (Join-Path $out 'summary.txt') -Encoding UTF8
Write-Output '===== SUMMARY ====='
$results | ForEach-Object { Write-Output $_ }
Write-Output ("failures={0}" -f $fail)
Write-Output ("evidence={0}" -f $out)
if ($fail -ne 0) { exit 1 }
exit 0
