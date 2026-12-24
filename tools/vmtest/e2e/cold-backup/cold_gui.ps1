# cold_gui.ps1 - drive the product GUI to stage "restart then cold backup".
# Runs inside the disposable Win10 guest. ASCII only (PS 5.1 no-BOM safe).
$ErrorActionPreference = 'Continue'
$data = if ($args.Count -gt 0) { $args[0] } else { 'C:\' }
$log = Join-Path $data 'cold-gui.txt'
function W($m) {
    $line = '[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'), $m
    Write-Host $line
    try { Add-Content -LiteralPath $log -Value $line -Encoding UTF8 } catch {}
}

$cs = @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public class W32 {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder sb, int n);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern int GetMenuItemCount(IntPtr hMenu);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetMenuString(IntPtr hMenu, uint item, StringBuilder sb, int n, uint flags);
    [DllImport("user32.dll")] public static extern bool GetMenuItemRect(IntPtr hWnd, IntPtr hMenu, uint item, out RECT r);
    [DllImport("user32.dll")] public static extern int GetMenuItemID(IntPtr hMenu, int pos);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder sb, int n);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
    public static int PostDrop(IntPtr h, string path) {
        int cb = 20 + (path.Length + 2) * 2;
        IntPtr p = Marshal.AllocHGlobal(cb);
        for (int i = 0; i < cb; i++) Marshal.WriteByte(p, i, 0);
        Marshal.WriteInt32(p, 0, 20);
        Marshal.WriteInt32(p, 16, 1);
        byte[] b = Encoding.Unicode.GetBytes(path);
        Marshal.Copy(b, 0, (IntPtr)((long)p + 20), b.Length);
        return PostMessage(h, 0x0233, p, IntPtr.Zero) ? 1 : 0;
    }
}
'@
try { Add-Type -TypeDefinition $cs -ErrorAction Stop } catch { W ('Add-Type FAIL: ' + $_.Exception.Message); exit 2 }

function Cls($h) {
    $sb = New-Object System.Text.StringBuilder 128
    [W32]::GetClassName($h, $sb, 128) | Out-Null
    return $sb.ToString()
}
function LParam($x, $y) { [IntPtr](($y -shl 16) -bor ($x -band 65535)) }
function ClickClient($h, $x, $y) {
    $lp = LParam $x $y
    [W32]::PostMessage($h, 0x0200, [IntPtr]0, $lp) | Out-Null
    Start-Sleep -Milliseconds 60
    [W32]::PostMessage($h, 0x0201, [IntPtr]1, $lp) | Out-Null
    Start-Sleep -Milliseconds 120
    [W32]::PostMessage($h, 0x0202, [IntPtr]0, $lp) | Out-Null
    Start-Sleep -Milliseconds 300
}
function ClickScreen($x, $y) {
    [W32]::SetCursorPos([int]$x, [int]$y) | Out-Null
    Start-Sleep -Milliseconds 120
    [W32]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 80
    [W32]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 400
}
function FindMain([int]$procId) {
    $script:found = [IntPtr]::Zero; $script:best = 0
    $cb = [W32+EnumProc]{
        param($h, $l)
        if (-not [W32]::IsWindowVisible($h)) { return $true }
        $p = [uint32]0; [W32]::GetWindowThreadProcessId($h, [ref]$p) | Out-Null
        if ($p -ne $script:guiPid) { return $true }
        $cn = Cls $h
        if ($cn -like 'tooltips*' -or $cn -eq '#32768') { return $true }
        $rc = New-Object W32+RECT; [W32]::GetWindowRect($h, [ref]$rc) | Out-Null
        $w = $rc.R - $rc.L; $hgt = $rc.B - $rc.T
        if ($w -gt 300 -and $hgt -gt 300 -and ($w * $hgt) -gt $script:best) {
            $script:best = $w * $hgt; $script:found = $h
        }
        return $true
    }
    [W32]::EnumWindows($cb, [IntPtr]::Zero) | Out-Null
    return $script:found
}
function WinText($h) {
    $sb = New-Object System.Text.StringBuilder 256
    [W32]::GetWindowText($h, $sb, 256) | Out-Null
    return $sb.ToString()
}
function FindVisibleDlg([int]$procId, [IntPtr]$main) {
    $script:dlg = [IntPtr]::Zero
    $cb = [W32+EnumProc]{
        param($h, $l)
        if ($h -eq $script:mainH -or -not [W32]::IsWindowVisible($h)) { return $true }
        $p = [uint32]0; [W32]::GetWindowThreadProcessId($h, [ref]$p) | Out-Null
        if ($p -ne $script:guiPid) { return $true }
        $cn = Cls $h
        $tt = WinText $h
        $rc = New-Object W32+RECT; [W32]::GetWindowRect($h, [ref]$rc) | Out-Null
        W ("dlg-cand class=$cn title=$tt rect=$($rc.L),$($rc.T),$($rc.R),$($rc.B)")
        if ($cn -like 'tooltips*' -or $cn -eq '#32768' -or $cn -eq 'IME') { return $true }
        if (($rc.B - $rc.T) -lt 100) { return $true }
        if ($cn -like '*Confirm*' -or $tt -like '*重启后备份*') { $script:dlg = $h; return $false }
        return $true
    }
    [W32]::EnumWindows($cb, [IntPtr]::Zero) | Out-Null
    return $script:dlg
}

function PressKey([byte]$vk) {
    [W32]::keybd_event($vk, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 60
    [W32]::keybd_event($vk, 0, 2, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 120
}
function PressAlt([byte]$vk) {
    [W32]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 60
    PressKey $vk
    [W32]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 200
}

$root = 'C:\zjnew'
$exe = Join-Path $root 'SeedRecoverUI.exe'
W "launch $exe"
Get-Process SeedRecoverUI -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
if (Test-Path (Join-Path $data 'zj')) {
    try {
        if (Test-Path $root) { Remove-Item $root -Recurse -Force -ErrorAction Stop }
        Copy-Item (Join-Path $data 'zj') $root -Recurse -Force -ErrorAction Stop
        W ('copied current zj to ' + $root)
    } catch { W ('copy zj FAIL: ' + $_.Exception.Message) }
}
if (Test-Path (Join-Path $root 'x64\SeedRecoverUI.exe')) {
    $exe = Join-Path $root 'x64\SeedRecoverUI.exe'
}
W ("selected exe=" + $exe + " exists=" + (Test-Path $exe))
$p = Start-Process -FilePath $exe -PassThru
$script:guiPid = $p.Id
$script:mainH = [IntPtr]::Zero
for ($i = 0; $i -lt 120; $i++) {
    $script:mainH = FindMain $p.Id
    if ($script:mainH -ne [IntPtr]::Zero) { break }
    Start-Sleep -Seconds 1
}
if ($script:mainH -eq [IntPtr]::Zero) { W 'FAIL: main window not found'; exit 3 }
W ("main=" + $script:mainH + " class=" + (Cls $script:mainH))
[W32]::ShowWindow($script:mainH, 5) | Out-Null
[W32]::SetForegroundWindow($script:mainH) | Out-Null
Start-Sleep -Seconds 3

$rc = New-Object W32+RECT
[W32]::GetClientRect($script:mainH, [ref]$rc) | Out-Null
$cw = $rc.R; $ch = $rc.B
$wr = New-Object W32+RECT
[W32]::GetWindowRect($script:mainH, [ref]$wr) | Out-Null
$ww = $wr.R - $wr.L; $wh = $wr.B - $wr.T
W "client=${cw}x${ch} window=${ww}x${wh} at ${wr.L},${wr.T}"

# Switch to the backup page by clicking the tab in real screen coordinates.
# The GUI spends ~60-90 s in startup collection; repeat the click so one lands
# after the UI thread is responsive.
for ($i = 0; $i -lt 15; $i++) {
    ClickScreen ([int]($wr.L + 387 * $ww / 1500)) ([int]($wr.T + 51 * $wh / 872))
    Start-Sleep -Seconds 5
}
W 'backup tab clicks sent'

# The backup destination must be a .wim/.esd on a non-system local drive.
$bk = $null
foreach ($d in (Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue)) {
    try {
        $v = Get-Volume -DriveLetter $d.Name -ErrorAction SilentlyContinue
        if ($v -and $v.FileSystemLabel -eq 'ZJBACKUP') { $bk = $d.Name }
    } catch {}
}
if (-not $bk) { W 'FAIL: ZJBACKUP not found'; exit 4 }
$dest = ($bk + ':\cold.wim')
W "dest=$dest"
[W32]::PostDrop($script:mainH, $dest) | Out-Null
Start-Sleep -Seconds 2

# Open More menu by real screen click, then choose "restart then backup".
ClickScreen ([int]($wr.L + 1305 * $ww / 1500)) ([int]($wr.T + 697 * $wh / 872))
Start-Sleep -Seconds 1
$menu = [W32]::FindWindow('#32768', $null)
if ($menu -eq [IntPtr]::Zero) {
    $script:menuH = [IntPtr]::Zero
    $cb = [W32+EnumProc]{ param($h,$l)
        if ((Cls $h) -eq '#32768' -and [W32]::IsWindowVisible($h)) { $script:menuH = $h; return $false }
        return $true }
    [W32]::EnumWindows($cb, [IntPtr]::Zero) | Out-Null
    $menu = $script:menuH
}
W ("menu=" + $menu)
if ($menu -eq [IntPtr]::Zero) { W 'FAIL: More menu not found'; exit 5 }
$hitItem = $false
$hmenu = [W32]::SendMessage($menu, 0x01E1, [IntPtr]::Zero, [IntPtr]::Zero)
W ("hmenu=" + $hmenu)
if ($hmenu -ne [IntPtr]::Zero) {
    $n = [W32]::GetMenuItemCount($hmenu)
    for ($i = 0; $i -lt $n; $i++) {
        $id = [W32]::GetMenuItemID($hmenu, $i)
        W ("menu[$i] id=" + $id)
        if ($id -eq 20) {
            $mr = New-Object W32+RECT
            [W32]::GetMenuItemRect($menu, $hmenu, [uint32]$i, [ref]$mr) | Out-Null
            W ("menu-rect=" + $mr.L + ',' + $mr.T + ',' + $mr.R + ',' + $mr.B)
            ClickScreen ([int](($mr.L + $mr.R) / 2)) ([int](($mr.T + $mr.B) / 2))
            $hitItem = $true
            break
        }
    }
}
if (-not $hitItem) {
    W 'menu item not found by text; keyboard fallback'
    [W32]::SetForegroundWindow($menu) | Out-Null
    Start-Sleep -Milliseconds 300
    for ($i = 0; $i -lt 3; $i++) {
        [W32]::PostMessage($menu, 0x0100, [IntPtr]0x28, [IntPtr]0) | Out-Null
        [W32]::PostMessage($menu, 0x0101, [IntPtr]0x28, [IntPtr]0) | Out-Null
        Start-Sleep -Milliseconds 250
    }
    [W32]::PostMessage($menu, 0x0100, [IntPtr]0x0D, [IntPtr]0) | Out-Null
    [W32]::PostMessage($menu, 0x0101, [IntPtr]0x0D, [IntPtr]0) | Out-Null
}
Start-Sleep -Seconds 3

$dlg = FindVisibleDlg $p.Id $script:mainH
W ("confirm=" + $dlg)
if ($dlg -eq [IntPtr]::Zero) { W 'FAIL: confirm dialog not found'; exit 6 }
$rc2 = New-Object W32+RECT
[W32]::GetClientRect($dlg, [ref]$rc2) | Out-Null
$dw = $rc2.R; $dh = $rc2.B
W "confirm-client=${dw}x${dh}"
[W32]::SetForegroundWindow($dlg) | Out-Null
Start-Sleep -Milliseconds 300
# Default focus is the left "cancel"; Tab moves to the right "start reboot".
PressKey 0x09
PressKey 0x0D
Start-Sleep -Seconds 2
if ([W32]::IsWindowVisible($dlg)) {
    W 'confirm still visible; click right button fallback'
    $wr2 = New-Object W32+RECT
    [W32]::GetWindowRect($dlg, [ref]$wr2) | Out-Null
    $dww = $wr2.R - $wr2.L; $dhh = $wr2.B - $wr2.T
    ClickScreen ([int]($wr2.L + 320 * $dww / 420)) ([int]($wr2.T + $dhh - 37))
    Start-Sleep -Seconds 2
}
W 'cold stage request sent'
exit 0
