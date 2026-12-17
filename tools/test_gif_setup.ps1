# GIF area setup: after the area is picked, a bar lets you type an exact size, lock the shape, then
# Record or Cancel. Run through the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_gif_setup.ps1"
param([string]$Out = (Join-Path $PSScriptRoot "..\test_out\gif_setup"))
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\Release\Canivete.exe"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$log = Join-Path $dir "logs\canivete.log"
New-Item -ItemType Directory -Force $Out | Out-Null
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Drawing; using System.Drawing.Imaging;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, string l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, System.Text.StringBuilder l);
  public static string Text(IntPtr h) { var s = new System.Text.StringBuilder(32); SendMessage(h, 0x000D, (IntPtr)32, s); return s.ToString(); }  // WM_GETTEXT
  public static void Capture(IntPtr h, string file) {
    RECT r; GetWindowRect(h, out r);
    using (var b = new Bitmap(r.r - r.l, r.b - r.t)) {
      using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(file, ImageFormat.Png);
    }
  }
}
"@
function Pt([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }
$script:fails = 0
function Check($ok, $what) { if ($ok) { "PASS  $what" } else { "FAIL  $what"; $script:fails++ } }
function LastLog($pattern) { if (Test-Path $log) { (Select-String -Path $log -Pattern $pattern | Select-Object -Last 1).Line } }
function Window($class) {
    for ($i = 0; $i -lt 50; $i++) {
        $h = [W]::FindWindow($class, [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { return $h }
        Start-Sleep -Milliseconds 100
    }
    return [IntPtr]::Zero
}
# Picks an area for a GIF and returns the setup bar.
function PickArea {
    & $exe --gif
    $ov = Window "CaniveteOverlay"
    if ($ov -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
    Start-Sleep -Milliseconds 300
    [void][W]::SendMessage($ov, 0x0201, [IntPtr]1, (Pt 200 200))
    [void][W]::SendMessage($ov, 0x0200, [IntPtr]1, (Pt 400 300))
    [void][W]::SendMessage($ov, 0x0200, [IntPtr]1, (Pt 600 400))
    [void][W]::SendMessage($ov, 0x0202, [IntPtr]0, (Pt 600 400))
    return Window "CaniveteGifSetup"
}
function SetEdit($bar, $id, $text) { [void][W]::SendMessage([W]::GetDlgItem($bar, $id), 0x000C, [IntPtr]::Zero, $text) }  # WM_SETTEXT
function Click($bar, $id) { [void][W]::SendMessage([W]::GetDlgItem($bar, $id), 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero) }  # BM_CLICK

Remove-Item $log -ErrorAction SilentlyContinue
$env:CANIVETE_GRAB_FAKE = "1"
$env:CANIVETE_GIF_FAKE = "1"
$env:CANIVETE_REC_SETUP = "1"
$app = Start-Process $exe -PassThru
Start-Sleep -Seconds 2
try {
    # 1. The bar shows the picked size; a typed size and the Lock box shape the area; Record uses it.
    $bar = PickArea
    Check ($bar -ne [IntPtr]::Zero) "setup bar shown after picking the area"
    if ($bar -ne [IntPtr]::Zero) {
        Start-Sleep -Milliseconds 400
        [W]::Capture($bar, (Join-Path $Out "setup_bar.png"))
        $picked = LastLog "GIF setup: \d+x\d+"
        $w0 = [W]::Text([W]::GetDlgItem($bar, 130)); $h0 = [W]::Text([W]::GetDlgItem($bar, 131))
        Check ($picked -match "setup: ${w0}x${h0}") "boxes show the picked size ($w0 x $h0; $picked)"
        Check (-not (LastLog "GIF recording started")) "nothing recorded yet"
        SetEdit $bar 130 "320"; SetEdit $bar 131 "200"
        Click $bar 134                                  # Lock: keeps 320 : 200
        SetEdit $bar 130 "400"
        $h1 = [W]::Text([W]::GetDlgItem($bar, 131))
        Check ($h1 -eq "250") "Lock: height follows the width (400 x $h1, want 250)"
        Click $bar 132                                  # Record
        Start-Sleep -Seconds 2
        $started = LastLog "GIF recording started"
        Check ($started -match "started: 400x250") "Record uses the typed size ($started)"
        Check (-not [W]::IsWindow($bar)) "setup bar gone once recording"
        & $exe --gif                                    # the hotkey again stops it
        $save = Window "CaniveteGifSave"
        Check ($save -ne [IntPtr]::Zero) "recording stopped, save window open"
        if ($save -ne [IntPtr]::Zero) { [void][W]::SendMessage($save, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) }  # WM_CLOSE
        Start-Sleep -Seconds 1
    }
    # 2. Cancel: nothing is recorded.
    $before = @(Select-String -Path $log -Pattern "GIF recording started").Count
    $bar = PickArea
    if ($bar -ne [IntPtr]::Zero) {
        Click $bar 133
        Start-Sleep -Seconds 1
        Check (-not [W]::IsWindow($bar)) "Cancel closes the bar"
        Check (@(Select-String -Path $log -Pattern "GIF recording started").Count -eq $before) "Cancel records nothing"
    } else { Check $false "setup bar shown (second time)" }
    # 3. The hotkey while the area is being set up cancels too.
    $bar = PickArea
    if ($bar -ne [IntPtr]::Zero) {
        & $exe --gif
        Start-Sleep -Seconds 1
        Check (-not [W]::IsWindow($bar)) "GIF hotkey during setup cancels"
        Check (@(Select-String -Path $log -Pattern "GIF recording started").Count -eq $before) "...and records nothing"
    } else { Check $false "setup bar shown (third time)" }
} finally {
    if (-not $app.HasExited) { $app.Kill() }
    Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe } | Stop-Process -Force
}
"$($script:fails) failed"
exit $script:fails
