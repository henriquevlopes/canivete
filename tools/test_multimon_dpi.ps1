# Region selection on several monitors with different scaling: the overlay must cover the whole
# desktop in physical pixels, and a drag must give exactly the pixels dragged over, on every monitor
# and across the seam between them. Run through the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_multimon_dpi.ps1"
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\Release\Canivete.exe"
$log = Join-Path $env:CANIVETE_TEST "logs\canivete.log"
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Collections.Generic; using System.Drawing; using System.Drawing.Imaging;
public static class W {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr p, IntPtr a, string c, string t);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int cx, int cy, uint f);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  public delegate bool P(IntPtr h, IntPtr dc, ref RECT r, IntPtr d);
  [DllImport("user32.dll")] public static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, P cb, IntPtr d);
  [DllImport("shcore.dll")] public static extern int GetDpiForMonitor(IntPtr h, int t, out uint x, out uint y);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public static void Capture(IntPtr h, string file) {
    RECT r; GetWindowRect(h, out r);
    using (var b = new Bitmap(r.r - r.l, r.b - r.t)) {
      using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(file, ImageFormat.Png);
    }
  }
  public static List<int[]> Monitors() {
    var l = new List<int[]>();
    EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (IntPtr h, IntPtr dc, ref RECT r, IntPtr d) => {
      uint x, y; GetDpiForMonitor(h, 0, out x, out y); l.Add(new int[] { r.l, r.t, r.r, r.b, (int)x }); return true; }, IntPtr.Zero);
    return l;
  }
}
"@
[void][W]::SetThreadDpiAwarenessContext([IntPtr]-4)  # physical pixels, like Canivete
function Pt([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }

$vx = [W]::GetSystemMetrics(76); $vy = [W]::GetSystemMetrics(77)
$vw = [W]::GetSystemMetrics(78); $vh = [W]::GetSystemMetrics(79)
$mons = [W]::Monitors()
"Virtual desktop {0},{1} {2}x{3}" -f $vx, $vy, $vw, $vh
foreach ($m in $mons) { "Monitor {0},{1}-{2},{3} at {4} dpi" -f $m[0], $m[1], $m[2], $m[3], $m[4] }
$dpis = $mons | ForEach-Object { $_[4] } | Sort-Object -Unique
if ($dpis.Count -lt 2) { "NOTE: all monitors have the same scaling; the mixed-DPI case is not exercised" }

function Overlay {
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 100
        $h = [W]::FindWindow("CaniveteOverlay", [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { Start-Sleep -Milliseconds 300; return $h }
    }
    "FAIL: overlay not found"; exit 1
}

Remove-Item $log -ErrorAction SilentlyContinue
$env:CANIVETE_GRAB_FAKE = "1"
Start-Process $exe
Start-Sleep -Seconds 2
$ok = $true

# 1. The overlay covers exactly the virtual desktop.
& $exe --region
$h = Overlay
$wr = New-Object W+RECT; $cr = New-Object W+RECT
[void][W]::GetWindowRect($h, [ref]$wr); [void][W]::GetClientRect($h, [ref]$cr)
$cover = $wr.l -eq $vx -and $wr.t -eq $vy -and $cr.r -eq $vw -and $cr.b -eq $vh
if (-not $cover) { $ok = $false }
"{0} overlay window {1},{2}-{3},{4} client {5}x{6} (dpi {7})" -f $(if ($cover) { "PASS" } else { "FAIL" }),
    $wr.l, $wr.t, $wr.r, $wr.b, $cr.r, $cr.b, [W]::GetDpiForWindow($h)
[void][W]::SendMessage($h, 0x0100, [IntPtr]0x1B, [IntPtr]0)  # Esc
Start-Sleep -Milliseconds 500

# 2. A drag on each monitor and one across the seam gives exactly the dragged pixels at the right place.
function Drag([int]$sx0, [int]$sy0, [int]$sx1, [int]$sy1, [string]$name) {  # screen coords
    & $exe --region
    $h = Overlay
    $x0 = $sx0 - $vx; $y0 = $sy0 - $vy; $x1 = $sx1 - $vx; $y1 = $sy1 - $vy
    [void][W]::SendMessage($h, 0x0201, [IntPtr]1, (Pt $x0 $y0))
    [void][W]::SendMessage($h, 0x0200, [IntPtr]1, (Pt (($x0 + $x1) / 2) (($y0 + $y1) / 2)))
    [void][W]::SendMessage($h, 0x0200, [IntPtr]1, (Pt $x1 $y1))
    [void][W]::SendMessage($h, 0x0202, [IntPtr]0, (Pt $x1 $y1))
    Start-Sleep -Seconds 2
    $line = (Select-String -Path $log -Pattern "Region capture" | Select-Object -Last 1).Line
    $want = "Region capture {0}x{1} at {2},{3}" -f ($sx1 - $sx0 + 1), ($sy1 - $sy0 + 1), $sx0, $sy0
    $pass = $line -and $line.EndsWith($want)
    if (-not $pass) { $script:ok = $false }
    "{0} {1}: want '{2}', got '{3}'" -f $(if ($pass) { "PASS" } else { "FAIL" }), $name, $want, $line
}
$i = 0
foreach ($m in $mons) {
    $i++
    Drag ($m[0] + 100) ($m[1] + 100) ($m[0] + 400) ($m[1] + 250) ("monitor $i ({0} dpi)" -f $m[4])
}
if ($mons.Count -gt 1) {  # across the seam between the first two monitors that touch side by side
    $a = $mons | Sort-Object { $_[0] } | Select-Object -First 1
    $b = $mons | Where-Object { $_[0] -eq $a[2] } | Select-Object -First 1
    if ($b) {
        $top = [math]::Max($a[1], $b[1]) + 100
        Drag ($a[2] - 200) $top ($a[2] + 199) ($top + 150) "across the seam"
    }
}

Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe } | Stop-Process -Force

# 3. The "Save GIF" window moved to a monitor with another scale grows or shrinks with it.
$lo = $mons | Sort-Object { $_[4] } | Select-Object -First 1
$hi = $mons | Sort-Object { $_[4] } | Select-Object -Last 1
if ($lo[4] -ne $hi[4]) {
    $env:CANIVETE_GIF_FAKE = "1"
    Start-Process $exe -ArgumentList "--gif-test", ($lo[0] + 50), ($lo[1] + 50), "320", "200", "1500"
    $save = [IntPtr]::Zero
    for ($i = 0; $i -lt 150 -and $save -eq [IntPtr]::Zero; $i++) {
        Start-Sleep -Milliseconds 200
        $f = [W]::FindWindow("CaniveteGifSave", [NullString]::Value)
        if ($f -ne [IntPtr]::Zero -and [W]::IsWindowVisible($f)) { $save = $f }
    }
    if ($save -eq [IntPtr]::Zero) { $ok = $false; "FAIL save window not found" }
    else {
        Start-Sleep -Milliseconds 500
        $b = [W]::FindWindowEx($save, [IntPtr]::Zero, "Button", [NullString]::Value)
        $w0 = New-Object W+RECT; $b0 = New-Object W+RECT
        [void][W]::GetWindowRect($save, [ref]$w0); [void][W]::GetWindowRect($b, [ref]$b0)
        $d0 = [W]::GetDpiForWindow($save)
        $out = Join-Path $root "test_out"; New-Item -ItemType Directory -Force $out | Out-Null
        [W]::Capture($save, (Join-Path $out "save_before_move.png"))
        [void][W]::SetWindowPos($save, [IntPtr]::Zero, $hi[0] + 100, $hi[1] + 100, 0, 0, 0x15)  # NOSIZE|NOZORDER|NOACTIVATE
        Start-Sleep -Milliseconds 500
        $w1 = New-Object W+RECT; $b1 = New-Object W+RECT
        [void][W]::GetWindowRect($save, [ref]$w1); [void][W]::GetWindowRect($b, [ref]$b1)
        $d1 = [W]::GetDpiForWindow($save)
        [W]::Capture($save, (Join-Path $out "save_after_move.png"))
        $want = $hi[4] / $lo[4]
        $rw = ($w1.r - $w1.l) / ($w0.r - $w0.l); $rb = ($b1.r - $b1.l) / ($b0.r - $b0.l)
        $pass = $d1 -eq $hi[4] -and [math]::Abs($rw - $want) -lt 0.05 -and [math]::Abs($rb - $want) -lt 0.05
        if (-not $pass) { $ok = $false }
        "{0} save window moved {1} -> {2} dpi: window x{3:N2}, button x{4:N2} (want x{5:N2})" -f `
            $(if ($pass) { "PASS" } else { "FAIL" }), $d0, $d1, $rw, $rb, $want
    }
    Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe } | Stop-Process -Force
}

Select-String -Path $log -Pattern "mismatch|failed|Out of memory" | ForEach-Object { "LOG: " + $_.Line }
if ($ok) { "PASS"; exit 0 } else { "FAIL"; exit 1 }
