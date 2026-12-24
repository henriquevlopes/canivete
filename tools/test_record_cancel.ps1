# Test of the recording bar's Cancel: it asks before the recording is thrown away. Uses the test picture
# (CANIVETE_GIF_FAKE). Run it on the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_record_cancel.ps1"
# Prints PASS/FAIL lines; the exit code is the number of failures. Pictures of the bar go to -Out.
param([string]$Exe = (Join-Path $PSScriptRoot "..\build\Release\Canivete.exe"),
      [string]$Out = (Join-Path $PSScriptRoot "..\test_out"), [string]$Theme = "dark")

$ErrorActionPreference = "Stop"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $dir "logs\canivete.log"
$env:CANIVETE_GIF_FAKE = "1"
$env:CANIVETE_BAR_VISIBLE = "1"
$script:fails = 0

Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Drawing; using System.Drawing.Imaging;
public static class C {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  // x, y in the bar's own 456 x 48 units
  public static void Click(IntPtr h, int x, int y) {
    SetThreadDpiAwarenessContext((IntPtr)(-4));
    RECT r; GetClientRect(h, out r);
    IntPtr p = (IntPtr)(((y * r.b / 48) << 16) | (x * r.r / 456));
    SendMessage(h, 0x0201, (IntPtr)1, p); SendMessage(h, 0x0202, IntPtr.Zero, p);
  }
  public static void Capture(IntPtr h, string file) {
    SetThreadDpiAwarenessContext((IntPtr)(-4));
    RECT r; GetClientRect(h, out r);
    using (var b = new Bitmap(r.r, r.b)) {
      using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(file, ImageFormat.Png);
    }
  }
}
"@

function Check($ok, $what) {
    if ($ok) { "PASS  $what" } else { "FAIL  $what"; $script:fails++ }
}
function StopAll {
    Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe } | Stop-Process -Force
    Start-Sleep -Milliseconds 300
}
function LogHas($pattern) { [bool](Select-String -Path $log -Pattern $pattern -Quiet -ErrorAction SilentlyContinue) }
function Window($class, [int]$sec = 10) {
    $end = (Get-Date).AddSeconds($sec)
    do {
        $h = [C]::FindWindow($class, [NullString]::Value)
        if ($h -ne [IntPtr]::Zero) { return $h }
        Start-Sleep -Milliseconds 100
    } while ((Get-Date) -lt $end)
    return [IntPtr]::Zero
}
function StartBar([int]$ms) {
    Start-Process $Exe -ArgumentList "--gif-test", "200", "200", "320", "200", "$ms"
    $h = Window "CaniveteGifBar"
    Start-Sleep -Milliseconds 1200  # past the first frame
    return $h
}

New-Item -ItemType Directory -Force $dir | Out-Null
[IO.File]::WriteAllText((Join-Path $dir "settings.ini"), "[General]`r`nCheckUpdates=0`r`nTheme=$Theme`r`n[Screenshot]`r`nCopyToClipboard=0`r`n")
Remove-Item $log -ErrorAction SilentlyContinue
try {
    # 1. Cancel asks; clicking the same place again keeps the recording.
    $bar = StartBar 60000
    Check ($bar -ne [IntPtr]::Zero) "recording bar shown"
    [C]::Capture($bar, (Join-Path $Out "bar_$Theme.png"))
    [C]::Click($bar, 408, 24)
    Start-Sleep -Milliseconds 700
    [C]::Capture($bar, (Join-Path $Out "bar_cancel_$Theme.png"))
    Check (([C]::IsWindow($bar)) -and -not (LogHas "recording cancelled")) "Cancel does not throw the recording away"
    [C]::Click($bar, 408, 24)
    Start-Sleep -Milliseconds 700
    Check (([C]::IsWindow($bar)) -and -not (LogHas "recording cancelled")) "a second click in the same place keeps recording"
    # 2. The normal buttons are back: Stop opens the save window.
    [C]::Click($bar, 320, 24)
    Check ((Window "CaniveteGifSave" 20) -ne [IntPtr]::Zero) "Stop still works after keeping the recording"
    StopAll
    # 3. Cancel, then Discard.
    $bar = StartBar 60000
    [C]::Click($bar, 408, 24)
    [C]::Click($bar, 230, 24)
    Start-Sleep -Milliseconds 1500
    Check ((LogHas "recording cancelled") -and -not [C]::IsWindow($bar)) "Discard throws the recording away"
    StopAll
    # 4. The recording ends while the question is up (its time ran out here): nothing is lost.
    $bar = StartBar 3500
    [C]::Click($bar, 408, 24)
    Check ((Window "CaniveteGifSave" 20) -ne [IntPtr]::Zero) "stopping with the question up keeps the recording"
} finally {
    StopAll
}
"$($script:fails) failure(s)"
exit $script:fails
