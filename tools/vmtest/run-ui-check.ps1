# run-ui-check.ps1 - fully automated runtime check for the main UI.
#
# What it verifies (all by starting the real packaged GUI and reading the
# rendered window, not by parsing XML):
#   - client size matches the current DPI (100% => 874x537, 200% => 1500x872)
#   - outermost top/left/right/bottom pixel is 1px black
#   - the 2px frame inset on top is gone (first content row is the top art)
#   - status bar position after the 30px decorative band (text/link colour bboxes)
#   - status text and forum link are on the same line / same colour
#   - Browse/Search buttons have no shadow (bright gap just outside them)
#   - the mode switch works and the backup page shows esd in the same
#     size/colour as BrowseSystemImage, with Silent/ESP/CPU on one line
#
# The script is deliberately ASCII-only: PowerShell 5.1 parses .ps1 as ANSI
# when there is no BOM, so CJK comments break the parser.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\vmtest\run-ui-check.ps1
#   powershell ... -File tools\vmtest\run-ui-check.ps1 -Exe "D:\...\1.0.1.28.exe"
#
# Evidence lands in temp/evidence/ui-check-<stamp>/ (restore.png, backup.png,
# verify.txt). Exit code 0 = all checks passed.

param(
    [string]$Exe = '',
    [string]$OutDir = '',
    [int]$TimeoutSecs = 30
)

$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent $scriptDir)
if (-not $Exe) { $Exe = Join-Path $root 'dist\SeedRecover-Portable.exe' }
if (-not (Test-Path -LiteralPath $Exe)) { throw "exe not found: $Exe" }
if (-not $OutDir) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $OutDir = Join-Path $root ("temp\evidence\ui-check-" + $stamp)
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text;

public class UiCheckNative {
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr ctx);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    public struct RECT { public int Left, Top, Right, Bottom; }
}
'@

[UiCheckNative]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

$script:fail = 0
$script:checks = 0

function Assert-True([string]$Name, [bool]$Ok, [string]$Detail = '') {
    $script:checks++
    if ($Ok) {
        Write-Output ("  {0,-52} PASS{1}" -f $Name, $(if ($Detail) { "  ($Detail)" } else { "" }))
    } else {
        $script:fail++
        Write-Output ("  {0,-52} FAIL{1}" -f $Name, $(if ($Detail) { "  ($Detail)" } else { "" }))
    }
}

function Get-Pixel($Bmp, [int]$X, [int]$Y) {
    if ($X -lt 0 -or $Y -lt 0 -or $X -ge $Bmp.Width -or $Y -ge $Bmp.Height) {
        return $null
    }
    return $Bmp.GetPixel($X, $Y)
}

function Is-Black($C) {
    return ($null -ne $C -and $C.R -eq 0 -and $C.G -eq 0 -and $C.B -eq 0)
}

function Is-Near($C, [int]$R, [int]$G, [int]$B, [int]$Tol = 2) {
    if ($null -eq $C) { return $false }
    return ([Math]::Abs($C.R - $R) -le $Tol -and
            [Math]::Abs($C.G - $G) -le $Tol -and
            [Math]::Abs($C.B - $B) -le $Tol)
}

function Find-ColorBox($Bmp, [int]$X0, [int]$Y0, [int]$X1, [int]$Y1,
                       [int]$R, [int]$G, [int]$B) {
    $minX = 999999; $minY = 999999; $maxX = -1; $maxY = -1; $count = 0
    $X0 = [Math]::Max(0, $X0); $Y0 = [Math]::Max(0, $Y0)
    $X1 = [Math]::Min($Bmp.Width, $X1); $Y1 = [Math]::Min($Bmp.Height, $Y1)
    for ($x = $X0; $x -lt $X1; $x++) {
        for ($y = $Y0; $y -lt $Y1; $y++) {
            $c = $Bmp.GetPixel($x, $y)
            if ($c.R -eq $R -and $c.G -eq $G -and $c.B -eq $B) {
                $count++
                if ($x -lt $minX) { $minX = $x }
                if ($x -gt $maxX) { $maxX = $x }
                if ($y -lt $minY) { $minY = $y }
                if ($y -gt $maxY) { $maxY = $y }
            }
        }
    }
    if ($count -eq 0) { return $null }
    return [pscustomobject]@{
        X0 = $minX; Y0 = $minY; X1 = $maxX; Y1 = $maxY
        W = ($maxX - $minX + 1); H = ($maxY - $minY + 1); Count = $count
    }
}

function Get-ClientSize([IntPtr]$Hwnd) {
    $r = New-Object UiCheckNative+RECT
    [UiCheckNative]::GetClientRect($Hwnd, [ref]$r) | Out-Null
    return @(($r.Right - $r.Left), ($r.Bottom - $r.Top))
}

function Save-Shot([IntPtr]$Hwnd, [string]$Path) {
    # Capture the client area only. PrintWindow(.., 2) returns the whole window
    # including the caption bar; at 100% DPI that is 874x537 while the design
    # coordinates scale to 874x508, so every vertical sample was shifted by the
    # ~29px caption. PW_CLIENTONLY|PW_RENDERFULLCONTENT = 3 keeps the pixel
    # assertions aligned at every DPI.
    $cr = New-Object UiCheckNative+RECT
    [UiCheckNative]::GetClientRect($Hwnd, [ref]$cr) | Out-Null
    $w = $cr.Right - $cr.Left
    $h = $cr.Bottom - $cr.Top
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    $ok = [UiCheckNative]::PrintWindow($Hwnd, $hdc, 3)
    $g.ReleaseHdc($hdc)
    $g.Dispose()
    $bmp.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    return @{ Bitmap = $bmp; Ok = $ok; W = $w; H = $h }
}

function Click-Client([IntPtr]$Hwnd, [int]$X, [int]$Y) {
    $lp = [IntPtr](($Y -shl 16) -bor ($X -band 0xFFFF))
    [UiCheckNative]::PostMessage($Hwnd, 0x0200, [IntPtr]0, $lp) | Out-Null
    [UiCheckNative]::PostMessage($Hwnd, 0x0201, [IntPtr]1, $lp) | Out-Null
    [UiCheckNative]::PostMessage($Hwnd, 0x0202, [IntPtr]0, $lp) | Out-Null
}

function Find-MainWindow([int]$Secs) {
    $deadline = (Get-Date).AddSeconds($Secs)
    while ((Get-Date) -lt $deadline) {
        $candidates = @(Get-Process | Where-Object {
            $_.ProcessName -match '^SeedRecover' -and $_.MainWindowHandle -ne 0
        })
        foreach ($p in $candidates) {
            $sb = New-Object System.Text.StringBuilder 256
            [UiCheckNative]::GetClassName([IntPtr]$p.MainWindowHandle, $sb, 256) | Out-Null
            if ($sb.ToString() -eq 'SeedRecoverUI' -or $p.MainWindowTitle -eq 'SeedRe' -or
                $p.MainWindowTitle -match 'SeedRe|SeedRecover') {
                return @{ Proc = $p; Hwnd = [IntPtr]$p.MainWindowHandle }
            }
        }
        Start-Sleep -Milliseconds 100
    }
    return $null
}

# Close an old instance first: a single-instance app would otherwise keep the
# old build on screen and the check would test the wrong binary.
$old = @(Get-Process | Where-Object { $_.ProcessName -match '^SeedRecover' })
foreach ($p in $old) {
    if ($p.MainWindowHandle -ne 0) { $p.CloseMainWindow() | Out-Null }
}
foreach ($p in $old) {
    if (-not $p.WaitForExit(3000)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
$started = Start-Process -FilePath $Exe -PassThru
$win = Find-MainWindow $TimeoutSecs
if (-not $win) {
    Stop-Process -Id $started.Id -Force -ErrorAction SilentlyContinue
    throw 'main window did not appear'
}
$hwnd = $win.Hwnd
$appPid = $win.Proc.Id

# Wait until PrintWindow has produced a non-trivial first frame.
$restore = $null
$deadline = (Get-Date).AddSeconds($TimeoutSecs)
while ((Get-Date) -lt $deadline) {
    $shot = Save-Shot $hwnd (Join-Path $OutDir 'restore.png')
    # Accept any real first frame. The window is ~874x537 at 100% DPI and
# ~1500x817 at 200%; the old >1000x700 guard was a 200%-only leftover and
# rejected the perfectly valid 100% render before any pixel assertion ran.
if ($shot.Ok -and $shot.Bitmap.Width -gt 600 -and $shot.Bitmap.Height -gt 350) {
        $restore = $shot
        break
    }
    $shot.Bitmap.Dispose()
    Start-Sleep -Milliseconds 100
}
if (-not $restore) { throw 'could not capture main window' }
$bmpR = $restore.Bitmap
$W = $bmpR.Width
$H = $bmpR.Height

$dpi = [UiCheckNative]::GetDpiForWindow($hwnd)
if ($dpi -le 0) { $dpi = 96 }
$t = ($dpi / 96.0) - 1.0
if ($t -lt -0.5) { $t = -0.5 }
$sx = 874.0 / 1500.0 + (1.0 - 874.0 / 1500.0) * $t
$sy = 520.0 / 844.0 + (1.0 - 520.0 / 844.0) * $t
if ($sx -lt 0.45) { $sx = 0.45 }; if ($sx -gt 2.0) { $sx = 2.0 }
if ($sy -lt 0.45) { $sy = 0.45 }; if ($sy -gt 2.0) { $sy = 2.0 }
$expW = [int][Math]::Round(1500.0 * $sx)
# main_skin::kWindowHeight is 872 since the 2026-12-05 height change (was 824).
$expH = [int][Math]::Round(872.0 * $sy)
$ox = 1
$oy = 1
$script:sx = $sx
$script:sy = $sy
$script:ox = $ox
$script:oy = $oy
function SX([int]$X) { return [int][Math]::Round($X * $script:sx) + $script:ox }
function SY([int]$Y) { return [int][Math]::Round($Y * $script:sy) + $script:oy }

Write-Output ("UI CHECK: exe={0}" -f $Exe)
Write-Output ("  window={0}x{1} dpi={2} expected={3}x{4}" -f $W, $H, $dpi, $expW, $expH)

Assert-True 'client size matches DPI' (($W -eq $expW) -and ($H -eq $expH)) ("{0}x{1}" -f $W, $H)

# 1px black outer border, and no second frame row/column just inside it.
$midX = [int]($W / 2); $midY = [int]($H / 2)
Assert-True 'outer border top 1px black' (Is-Black (Get-Pixel $bmpR $midX 0))
Assert-True 'outer border left 1px black' (Is-Black (Get-Pixel $bmpR 0 $midY))
Assert-True 'outer border right 1px black' (Is-Black (Get-Pixel $bmpR ($W - 1) $midY))
Assert-True 'outer border bottom 1px black' (Is-Black (Get-Pixel $bmpR $midX ($H - 1)))
$top1 = Get-Pixel $bmpR $midX 1
Assert-True 'no 2px frame inset at top' (-not (Is-Near $top1 232 238 242 2)) ("pixel=({0},{1},{2})" -f $top1.R, $top1.G, $top1.B)

# 2026-12-02: the inactive tab must have a translucent pill, and the blue
# table tray must start below the "step 2" title, not cover it.
# Compare the pill with the same x column just above the host: at 100% the
# top-art gradient varies with x, so x=600 is not a valid baseline.
$tabPill = Get-Pixel $bmpR (SX 470) (SY 20)
$header = Get-Pixel $bmpR (SX 470) (SY 8)
$pillDiff = if ($tabPill -and $header) {
    @([Math]::Abs($tabPill.R - $header.R), [Math]::Abs($tabPill.G - $header.G),
      [Math]::Abs($tabPill.B - $header.B)) | Measure-Object -Maximum
} else { $null }
Assert-True 'inactive tab has translucent background' (
    $null -ne $pillDiff -and $pillDiff.Maximum -ge 6)
$hostLeft = Get-Pixel $bmpR (SX 35) (SY 44)
$hostRight = Get-Pixel $bmpR (SX 503) (SY 44)
$hostGap = Get-Pixel $bmpR (SX 270) (SY 44)
Assert-True 'tab host spans both tabs' (
    $null -ne $hostLeft -and $null -ne $hostRight -and $null -ne $hostGap -and
    (Is-Near $hostLeft $tabPill.R $tabPill.G $tabPill.B 6) -and
    (Is-Near $hostRight $tabPill.R $tabPill.G $tabPill.B 6) -and
    (Is-Near $hostGap $tabPill.R $tabPill.G $tabPill.B 12))
$trayTopCard = Get-Pixel $bmpR (SX 1300) (SY 370)
$trayTopBlue = Get-Pixel $bmpR (SX 1300) (SY 420)
Assert-True 'step2 tray starts below title' (
    $null -ne $trayTopCard -and $null -ne $trayTopBlue -and
    $trayTopCard.R -ge 245 -and $trayTopBlue.R -lt 235 -and
    $trayTopBlue.B -gt $trayTopBlue.R)

# 2026-12-02: verify the two 30px decorative bands really come from the
# user-provided images (not the old 23px asset / old top-art strip). Sample
# only at 200%, where the source pixels map 1:1 into the screenshot.
if ($sy -gt 0.99) {
    $skinDir = Join-Path $root 'skin'
    $bbPath = Join-Path $skinDir 'bottom-band.png'
    $tbPath = Join-Path $skinDir 'top-band.png'
    if ((Test-Path $bbPath) -and (Test-Path $tbPath)) {
        $bb = New-Object System.Drawing.Bitmap($bbPath)
        $tb = New-Object System.Drawing.Bitmap($tbPath)
        $bottomOk = $true; $topOk = $true
        foreach ($x in @(200, 700, 1200)) {
            $s = $bb.GetPixel([Math]::Min($x, $bb.Width - 1), 15)
            $d = Get-Pixel $bmpR $x 746
            if (-not (Is-Near $d $s.R $s.G $s.B 12)) { $bottomOk = $false }
            $s = $tb.GetPixel([Math]::Min($x, $tb.Width - 1), 15)
            $d = Get-Pixel $bmpR $x 102
            if (-not (Is-Near $d $s.R $s.G $s.B 12)) { $topOk = $false }
        }
        $bb.Dispose(); $tb.Dispose()
        Assert-True 'bottom 30px band image used' $bottomOk
        Assert-True 'top 30px band image used' $topOk
    }
}

# Status bar: exact #4A7B8B text pixels in the lower region. At 200% the
# status text glyph top is expected at design y=782; at other DPI it scales.
$status = Find-ColorBox $bmpR (SX 60) (SY 735) (SX 1235) $H 74 123 139
$link = Find-ColorBox $bmpR (SX 1260) (SY 735) (SX 1448) $H 74 123 139
Assert-True 'status text colour #4A7B8B found' ($null -ne $status)
Assert-True 'forum link colour #4A7B8B found' ($null -ne $link)
if ($status) {
    # StatusText is at design y=810 in the 872-high skin; its glyph top is
    # design y=826 (was 782 in the old 824-high layout).
    $wantTop = SY 826
    Assert-True 'status bar position (872 layout)' ([Math]::Abs($status.Y0 - $wantTop) -le 4) ("top={0} want~{1}" -f $status.Y0, $wantTop)
}
if ($status -and $link) {
    $sameLine = ([Math]::Abs($status.Y0 - $link.Y0) -le 2 -and
                 [Math]::Abs($status.Y1 - $link.Y1) -le 2)
    Assert-True 'status text and link share a line' $sameLine
}

# Browse button shadow: the card gap just right of BrowseBtn must stay bright.
$gapBrowse = Find-ColorBox $bmpR (SX 493) (SY 190) (SX 505) (SY 210) 252 251 251
$darkBrowse = $false
for ($x = (SX 493); $x -le (SX 505); $x++) {
    $c = Get-Pixel $bmpR $x (SY 200)
    if ($c -and ($c.R -lt 240 -or $c.G -lt 240 -or $c.B -lt 240)) { $darkBrowse = $true }
}
Assert-True 'Browse button has no shadow' (-not $darkBrowse)

# Search button shadow (restore mode).
$darkSearch = $false
for ($x = (SX 1408); $x -le (SX 1418); $x++) {
    $c = Get-Pixel $bmpR $x (SY 200)
    if ($c -and ($c.R -lt 240 -or $c.G -lt 240 -or $c.B -lt 240)) { $darkSearch = $true }
}
Assert-True 'Search button has no shadow' (-not $darkSearch)

# Browse text size/colour (compared with esd on the backup page).
$browse = Find-ColorBox $bmpR (SX 235) (SY 157) (SX 491) (SY 229) 36 78 97
Assert-True 'Browse text #244E61 found' ($null -ne $browse)

# Click the "system>file" tab and wait for the combo text colour to appear.
$tabX = SX 385; $tabY = SY 44
$backupBmp = $null
$deadline = (Get-Date).AddSeconds(8)
while ((Get-Date) -lt $deadline) {
    Click-Client $hwnd $tabX $tabY
    Start-Sleep -Milliseconds 150
    $shot = Save-Shot $hwnd (Join-Path $OutDir 'backup.png')
    $probe = Find-ColorBox $shot.Bitmap (SX 1260) (SY 150) (SX 1410) (SY 235) 36 78 97
    if ($probe) { $backupBmp = $shot.Bitmap; break }
    $shot.Bitmap.Dispose()
}
Assert-True 'mode switch to backup page' ($null -ne $backupBmp)
if ($backupBmp) {
    $W2 = $backupBmp.Width; $H2 = $backupBmp.Height
    $esd = Find-ColorBox $backupBmp (SX 1260) (SY 150) (SX 1410) (SY 235) 36 78 97
    Assert-True 'esd text #244E61 found' ($null -ne $esd)
    if ($browse -and $esd) {
        Assert-True 'esd same text height as Browse' ([Math]::Abs($browse.H - $esd.H) -le 1) ("browse={0} esd={1}" -f $browse.H, $esd.H)
    }
    $silent = Find-ColorBox $backupBmp (SX 560) (SY 633) (SX 710) (SY 703) 8 8 8
    $esp = Find-ColorBox $backupBmp (SX 740) (SY 633) (SX 980) (SY 703) 8 8 8
    $cpu = Find-ColorBox $backupBmp (SX 995) (SY 633) (SX 1175) (SY 703) 27 36 50
    Assert-True 'Silent text found' ($null -ne $silent)
    Assert-True 'ESP text found' ($null -ne $esp)
    Assert-True 'CPU text found' ($null -ne $cpu)
    if ($silent -and $esp -and $cpu) {
        $tops = @($silent.Y0, $esp.Y0, $cpu.Y0)
        $bots = @($silent.Y1, $esp.Y1, $cpu.Y1)
        $aligned = (($tops | Measure-Object -Maximum).Maximum - ($tops | Measure-Object -Minimum).Minimum -le 2) -and
                   (($bots | Measure-Object -Maximum).Maximum - ($bots | Measure-Object -Minimum).Minimum -le 2)
        Assert-True 'Silent/ESP/CPU on one line' $aligned ("tops={0}; bottoms={1}" -f ($tops -join ','), ($bots -join ','))
    }
}

# Close the test instance gracefully.
[UiCheckNative]::PostMessage($hwnd, 0x0010, [IntPtr]0, [IntPtr]0) | Out-Null
if (-not $win.Proc.WaitForExit(5000)) {
    Get-Process | Where-Object { $_.ProcessName -match '^SeedRecover' } |
        Stop-Process -Force -ErrorAction SilentlyContinue
}

# Persist machine-readable evidence.
$lines = @(
    ("exe={0}" -f $Exe),
    ("window={0}x{1}" -f $W, $H),
    ("dpi={0} expected={1}x{2}" -f $dpi, $expW, $expH)
)
if ($status) { $lines += ("status_bbox={0},{1},{2},{3}" -f $status.X0, $status.Y0, $status.X1, $status.Y1) }
if ($link)   { $lines += ("link_bbox={0},{1},{2},{3}" -f $link.X0, $link.Y0, $link.X1, $link.Y1) }
if ($browse) { $lines += ("browse_bbox={0},{1},{2},{3}" -f $browse.X0, $browse.Y0, $browse.X1, $browse.Y1) }
if ($esd)    { $lines += ("esd_bbox={0},{1},{2},{3}" -f $esd.X0, $esd.Y0, $esd.X1, $esd.Y1) }
if ($silent) { $lines += ("silent_bbox={0},{1},{2},{3}" -f $silent.X0, $silent.Y0, $silent.X1, $silent.Y1) }
if ($esp)    { $lines += ("esp_bbox={0},{1},{2},{3}" -f $esp.X0, $esp.Y0, $esp.X1, $esp.Y1) }
if ($cpu)    { $lines += ("cpu_bbox={0},{1},{2},{3}" -f $cpu.X0, $cpu.Y0, $cpu.X1, $cpu.Y1) }
$lines += ("checks={0} failures={1}" -f $script:checks, $script:fail)
$lines | Set-Content -Path (Join-Path $OutDir 'verify.txt') -Encoding UTF8

$bmpR.Dispose()
if ($backupBmp) { $backupBmp.Dispose() }

Write-Output ("UI CHECK: {0} checks, {1} failures; evidence={2}" -f $script:checks, $script:fail, $OutDir)
if ($script:fail -ne 0) { exit 1 }
exit 0
