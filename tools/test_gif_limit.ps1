# Test of the GIF recording size limit: a test picture where every pixel changes every frame (like a
# game in full screen, CANIVETE_GIF_FAKE=noise) with a small limit (CANIVETE_GIF_MAX_MB). The recording
# must stop itself early, say why, and still give a GIF that can be saved and opened.
# Run it on the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_gif_limit.ps1"
# Needs Python with Pillow. Prints PASS/FAIL lines; the exit code is the number of failures.
param([string]$Exe = (Join-Path $PSScriptRoot "..\build\Release\Canivete.exe"))

$ErrorActionPreference = "Stop"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$Exe = (Resolve-Path $Exe).Path
$log = Join-Path $dir "logs\canivete.log"
$script:fails = 0

Add-Type @"
using System; using System.Runtime.InteropServices;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
}
"@

function Check($ok, $what) {
    if ($ok) { "PASS  $what" } else { "FAIL  $what"; $script:fails++ }
}
function LogLines { if (Test-Path $log) { @(Get-Content $log -Encoding UTF8) } else { @() } }
function WaitLog($pattern, [int]$sec = 20) {
    $end = (Get-Date).AddSeconds($sec)
    do {
        $hit = LogLines | Where-Object { $_ -match $pattern } | Select-Object -First 1
        if ($hit) { return $hit }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $end)
    return $null
}

Get-ChildItem $dir -Exclude hidden_test_output.txt -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
$shots = Join-Path $dir "shots"
New-Item -ItemType Directory -Force $shots | Out-Null
$ini = "[Screenshot]`r`nFolder=$shots`r`nOpenEditor=0`r`nShowNotification=0`r`n" +
       "[General]`r`nCheckUpdates=0`r`n[Maintenance]`r`nDailyCheck=0`r`n[Gif]`r`nFolder=$shots`r`n"
[IO.File]::WriteAllText((Join-Path $dir "settings.ini"), $ini)

$env:CANIVETE_GIF_FAKE = "noise"
$env:CANIVETE_GIF_MAX_MB = "20"   # 640x480 at 3 bytes a pixel: about 22 frames, under a second
$app = Start-Process $Exe -ArgumentList "--gif-test", "0", "0", "640", "480", "10000" -PassThru
try {
    $stop = WaitLog "GIF recording stopped: (\d+) ms, (\d+) KB of changes" 20
    $ms = if ($stop -match "stopped: (\d+) ms, (\d+) KB") { [int]$Matches[1] } else { -1 }
    $kb = if ($stop) { [int]$Matches[2] } else { -1 }
    Check ($ms -gt 0 -and $ms -lt 5000) "limit: stopped itself early ($ms ms of 10000)"
    Check ($kb -gt 20 * 1024 -and $kb -lt 22 * 1024) "limit: stopped just past the limit ($kb KB, limit 20480 KB)"
    Check (WaitLog "GIF recording hit the size limit \(20" 5) "limit: logged why it stopped"
    # 3 bytes a pixel: one full 640x480 frame is 900 KB (it was 1200 KB with 4 bytes).
    $frames = [math]::Round($kb / 900)
    Check ($frames -ge 20 -and $frames -le 24) "format: 3 bytes a pixel ($kb KB is about $frames full frames)"

    $save = [IntPtr]::Zero
    $end = (Get-Date).AddSeconds(40)
    while ($save -eq [IntPtr]::Zero -and (Get-Date) -lt $end) {
        $h = [W]::FindWindow("CaniveteGifSave", [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { $save = $h } else { Start-Sleep -Milliseconds 200 }
    }
    Check ($save -ne [IntPtr]::Zero) "save window opened"
    $end = (Get-Date).AddSeconds(90)
    while ($save -ne [IntPtr]::Zero -and (Get-Date) -lt $end) {
        if (@(110, 111, 112 | Where-Object { [W]::IsWindowEnabled([W]::GetDlgItem($save, $_)) }).Count -eq 3) { break }
        Start-Sleep -Milliseconds 300
    }
    $end = (Get-Date).AddSeconds(60)
    while ($save -ne [IntPtr]::Zero -and [W]::IsWindow($save) -and (Get-Date) -lt $end) {
        [W]::PostMessage($save, 0x111, [IntPtr]1, [IntPtr]::Zero) | Out-Null   # Enter (IDOK)
        Start-Sleep -Milliseconds 500
    }
    $gif = Get-ChildItem $shots -Filter *.gif -Recurse | Select-Object -Last 1
    Check ($gif) "GIF saved"
    if ($gif) {
        $py = "from PIL import Image; im=Image.open(r'$($gif.FullName)'); print(im.n_frames, im.size[0], im.size[1])"
        $out = (& python -c $py) -split " "
        Check ([int]$out[0] -ge 10 -and [int]$out[1] -eq 640 -and [int]$out[2] -eq 480) "GIF opens: $($out[0]) frames, $($out[1])x$($out[2])"
    }
} finally {
    if (-not $app.HasExited) { $app.Kill(); $app.WaitForExit() }
}
exit $script:fails
