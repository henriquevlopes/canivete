# Test of the animated WebP choice in the GIF save window, with the test picture (CANIVETE_GIF_FAKE).
# Run it on the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_webp.ps1"
# Needs Python with Pillow. Prints PASS/FAIL lines; the exit code is the number of failures.
param([string]$Exe = (Join-Path $PSScriptRoot "..\build\Release\Canivete.exe"),
      [string]$Out = (Join-Path $PSScriptRoot "..\test_out"))

$ErrorActionPreference = "Stop"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $dir "logs\canivete.log"
$env:CANIVETE_GIF_FAKE = "1"
$env:CANIVETE_GRAB_FAKE = "1"
$script:fails = 0

Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Drawing; using System.Drawing.Imaging;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
  [DllImport("user32.dll")] public static extern bool RedrawWindow(IntPtr h, IntPtr r, IntPtr g, uint f);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public static void Capture(IntPtr h, string file) {
    RECT r; GetWindowRect(h, out r);
    using (var b = new Bitmap(r.r - r.l, r.b - r.t)) {
      using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(file, ImageFormat.Png);
    }
  }
}
"@

function Check($ok, $what) {
    if ($ok) { "PASS  $what" } else { "FAIL  $what"; $script:fails++ }
}
function LogLines { if (Test-Path $log) { @(Get-Content $log -Encoding UTF8) } else { @() } }
function WaitLog($pattern, [int]$sec = 20) {
    $end = (Get-Date).AddSeconds($sec)
    do {
        $hit = LogLines | Where-Object { $_ -match $pattern } | Select-Object -Last 1
        if ($hit) { return $hit }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $end)
    return $null
}
function Window($class, [int]$sec = 40) {
    $end = (Get-Date).AddSeconds($sec)
    do {
        $h = [W]::FindWindow($class, [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { return $h }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $end)
    return [IntPtr]::Zero
}
function WriteIni {
    $ini = "[Screenshot]`r`nFolder=$dir\shots`r`nOpenEditor=0`r`nShowNotification=0`r`n" +
           "[General]`r`nCheckUpdates=0`r`n[Maintenance]`r`nDailyCheck=0`r`n" +
           "[Gif]`r`nFolder=$dir\shots`r`n[Video]`r`nSound=0`r`nFolder=$dir\shots`r`n"
    [IO.File]::WriteAllText((Join-Path $dir "settings.ini"), $ini)
}

Get-ChildItem $dir -Exclude hidden_test_output.txt -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
New-Item -ItemType Directory -Force (Join-Path $dir "shots") | Out-Null
$app = $null
try {
    # ---- GIF recording: the WebP button is there, gets a size and saves a .webp ------------------
    WriteIni
    $app = Start-Process $Exe -ArgumentList "--gif-test", "0", "0", "320", "200", "3000" -PassThru
    $save = Window "CaniveteGifSave"
    Check ($save -ne [IntPtr]::Zero) "gif: save window open"
    $btn = [W]::GetDlgItem($save, 114)   # IDC_PRESET0 + 4
    Check ($btn -ne [IntPtr]::Zero) "gif: WebP button there"
    $end = (Get-Date).AddSeconds(90)
    while ((Get-Date) -lt $end -and -not [W]::IsWindowEnabled($btn)) { Start-Sleep -Milliseconds 300 }
    Check ([W]::IsWindowEnabled($btn)) "gif: WebP made (button enabled)"
    $made = WaitLog "WebP: .* in \d+ ms" 5
    "      $made"
    [W]::RedrawWindow($save, [IntPtr]::Zero, [IntPtr]::Zero, 0x185) | Out-Null
    Start-Sleep -Milliseconds 700
    [W]::Capture($save, (Join-Path $Out "save_gif_webp.png"))
    [W]::PostMessage($save, 0x111, [IntPtr]114, [IntPtr]::Zero) | Out-Null   # WM_COMMAND: the WebP button
    $end = (Get-Date).AddSeconds(20)
    while ([W]::IsWindow($save) -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 300 }
    Check (-not [W]::IsWindow($save)) "gif: saved, window closed"
    $saved = WaitLog "WebP saved \(webp, .*\) -> " 5
    "      $saved"
    $f = Get-ChildItem (Join-Path $dir "shots") -Filter *.webp | Select-Object -Last 1
    Check ($null -ne $f) "gif: .webp file in the GIFs folder"
    if ($f) {
        Copy-Item $f.FullName (Join-Path $Out "test.webp") -Force
        $py = "from PIL import Image`nim=Image.open(r'$($f.FullName)')`nd=0`nfor i in range(im.n_frames):`n    im.seek(i); d+=im.info.get('duration',0)`nprint(im.format, im.size, im.n_frames, d, getattr(im,'is_animated',False))"
        $r = ($py | python -I -) -join " "
        "      $r"
        Check ($r -match "^WEBP \(320, 200\) (\d+)" -and [int]$Matches[1] -gt 5) "gif: valid animated WebP, 320x200, several frames"
    }
    $set = Get-Content (Join-Path $dir "settings.ini") -Raw
    Check ($set -match "Preset=webp") "gif: WebP remembered as the choice for next time"
    if (-not $app.HasExited) { $app.Kill(); $app.WaitForExit() }

    # ---- Video recording: no WebP button --------------------------------------------------------
    WriteIni
    $app = Start-Process $Exe -ArgumentList "--mp4-test", "0", "0", "320", "240", "1500" -PassThru
    $save = Window "CaniveteGifSave"
    Check ($save -ne [IntPtr]::Zero) "video: save window open"
    Check ([W]::GetDlgItem($save, 113) -ne [IntPtr]::Zero -and [W]::GetDlgItem($save, 114) -eq [IntPtr]::Zero) "video: Discord choice, no WebP button"
    [W]::Capture($save, (Join-Path $Out "save_video_no_webp.png"))
} finally {
    if ($app -and -not $app.HasExited) { $app.Kill(); $app.WaitForExit() }
    Remove-Item Env:CANIVETE_GIF_FAKE, Env:CANIVETE_GRAB_FAKE -ErrorAction SilentlyContinue
}
"$($script:fails) failed"
exit $script:fails
