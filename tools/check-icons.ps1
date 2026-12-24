param(
    [string]$Path = 'dist',
    [switch]$RequirePortable
)
# Verify the user-facing icon policy (2026-11-16, docs/ui-design §19):
#   only the GUI entry points + the GUI single-file stub carry the brand icon.
# Reads the PE resource directory directly (no filename guessing).
$ErrorActionPreference = 'Stop'

function Get-PeHasGroupIcon([string]$file) {
    $b = [System.IO.File]::ReadAllBytes($file)
    if ($b.Length -lt 0x40) { return $false }
    $lf = [BitConverter]::ToInt32($b, 0x3C)
    if ($lf -le 0 -or $lf + 24 -ge $b.Length) { return $false }
    if ($b[$lf] -ne 0x50 -or $b[$lf + 1] -ne 0x45) { return $false }
    $coff = $lf + 4
    $nsec = [BitConverter]::ToUInt16($b, $coff + 2)
    $optSize = [BitConverter]::ToUInt16($b, $coff + 16)
    $opt = $coff + 20
    $magic = [BitConverter]::ToUInt16($b, $opt)
    if ($magic -eq 0x10b) { $dd = $opt + 96 }
    elseif ($magic -eq 0x20b) { $dd = $opt + 112 }
    else { return $false }
    $nRva = [BitConverter]::ToUInt32($b, $dd - 4)
    if ($nRva -lt 3) { return $false }
    $rsrcRva = [BitConverter]::ToUInt32($b, $dd + 2 * 8)
    if ($rsrcRva -eq 0) { return $false }

    $sec = $opt + $optSize
    $rsrcOff = -1
    for ($i = 0; $i -lt $nsec; $i++) {
        $s = $sec + $i * 40
        if ($s + 40 -gt $b.Length) { break }
        $vsz = [BitConverter]::ToUInt32($b, $s + 8)
        $va = [BitConverter]::ToUInt32($b, $s + 12)
        $rsz = [BitConverter]::ToUInt32($b, $s + 16)
        $raw = [BitConverter]::ToUInt32($b, $s + 20)
        $span = [Math]::Max($vsz, $rsz)
        if ($rsrcRva -ge $va -and $rsrcRva -lt ($va + $span)) {
            $rsrcOff = $raw + ($rsrcRva - $va)
        }
    }
    if ($rsrcOff -lt 0 -or $rsrcOff + 16 -gt $b.Length) { return $false }

    $named = [BitConverter]::ToUInt16($b, $rsrcOff + 12)
    $ids = [BitConverter]::ToUInt16($b, $rsrcOff + 14)
    $total = $named + $ids
    for ($i = 0; $i -lt $total; $i++) {
        $e = $rsrcOff + 16 + $i * 8
        if ($e + 8 -gt $b.Length) { break }
        $nameField = [BitConverter]::ToUInt32($b, $e)
        $isDir = ($nameField -band 0x80000000) -ne 0
        if (-not $isDir) {
            $typeId = $nameField -band 0xFFFF
            if ($typeId -eq 14) { return $true }   # RT_GROUP_ICON
        }
    }
    return $false
}

if (-not (Test-Path -LiteralPath $Path)) {
    Write-Host ("check-icons: FAIL missing path: " + $Path)
    exit 2
}
$root = (Resolve-Path -LiteralPath $Path).Path.TrimEnd('\')
$fail = 0
$checked = 0
$seenPortable = $false
$seenPortableCli = $false

foreach ($f in (Get-ChildItem -LiteralPath $root -Recurse -Filter *.exe -File)) {
    $rel = $f.FullName.Substring($root.Length + 1).ToLowerInvariant()
    $known = $true
    $want = $false
    switch ($rel) {
        'seedrecoverui.exe'                { $want = $true }
        'x64\seedrecoverui.exe'            { $want = $true }
        'seedrecover-portable.exe'         { $want = $true; $seenPortable = $true }
        'bootfiles\portable-stub-gui.exe' { $want = $true }
        'seedrecover-portable-cli.exe'     { $want = $false; $seenPortableCli = $true }
        'seedrecoverupdater.exe'           { $want = $false }
        'bootfiles\portable-stub.exe'     { $want = $false }
        'seedrecover.exe'                  { $want = $false }
        'x64\seedrecover.exe'              { $want = $false }
        'seedrecoverui_x86.exe'            { $want = $false }
        'seedrecover_x86.exe'              { $want = $false }
        default {
            if ($rel -like 'seedrecovercheck*.exe' -or
                $rel -like 'x64\seedrecovercheck*.exe' -or
                $rel -like 'bootfiles\zj-*.exe') {
                $want = $false
            } else {
                $known = $false
            }
        }
    }
    if (-not $known) {
        Write-Host ("check-icons: FAIL unknown executable (no icon policy): " + $rel)
        $fail++
        continue
    }
    $has = try { Get-PeHasGroupIcon $f.FullName } catch { 'ERR' }
    $ok = ($has -eq $want)
    if (-not $ok) {
        $mark = if ($has -eq $true) { 'ICON' } elseif ($has -eq $false) { 'none' } else { 'ERR ' }
        Write-Host ("check-icons: FAIL " + $rel + " has " + $mark + ", expected " +
                    $(if ($want) { 'ICON' } else { 'none' }))
        $fail++
    }
    $checked++
}

if ($RequirePortable) {
    if (-not $seenPortable) {
        Write-Host "check-icons: FAIL missing SeedRecover-Portable.exe"
        $fail++
    }
    if (-not $seenPortableCli) {
        Write-Host "check-icons: FAIL missing SeedRecover-Portable-CLI.exe"
        $fail++
    }
}

if ($fail -gt 0) {
    Write-Host ("check-icons: FAIL (" + $fail + " problem(s), " + $checked + " checked)")
    exit 1
}
Write-Host ("check-icons: PASS (" + $checked + " exe checked)")
exit 0
