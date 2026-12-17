# Recent captures grid: a click on a tile opens it, the copy button (shown on the tile under the mouse)
# puts it on the clipboard: a screenshot as a picture, a GIF or video as the file.
# Run it on the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_recent.ps1"
# Uses the clipboard (restores text that was on it). Prints PASS/FAIL lines; the exit code is the number of failures.
param([string]$Exe = (Join-Path $PSScriptRoot "..\build\Release\Canivete.exe"),
      [string]$Out = (Join-Path $PSScriptRoot "..\test_out"))

$ErrorActionPreference = "Stop"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $dir "logs\canivete.log"
$script:fails = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { "PASS $what" } else { "FAIL $what"; $script:fails++ }
}

Add-Type -AssemblyName System.Windows.Forms
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Drawing; using System.Drawing.Imaging;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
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
function Pt([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }

# Captures in private folders: a screenshot (newest), a GIF, a video, then older screenshots.
$data = Join-Path $dir "recent_data"
Remove-Item $data -Recurse -Force -ErrorAction SilentlyContinue
$shots = New-Item -ItemType Directory -Force (Join-Path $data "shots")
$gifs = New-Item -ItemType Directory -Force (Join-Path $data "gifs")
$vids = New-Item -ItemType Directory -Force (Join-Path $data "videos")
$bmp = New-Object System.Drawing.Bitmap 900, 560
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::SteelBlue)
$g.FillEllipse([System.Drawing.Brushes]::Orange, 250, 120, 400, 320)
$g.Dispose()
$png = Join-Path $shots "Screenshot test.png"; $bmp.Save($png, [System.Drawing.Imaging.ImageFormat]::Png)
$gif = Join-Path $gifs "Recording test.gif"; $bmp.Save($gif, [System.Drawing.Imaging.ImageFormat]::Gif)
$bmp.Dispose()
$mp4 = Join-Path $vids "Video test.mp4"; [IO.File]::WriteAllBytes($mp4, [byte[]](1..64))
(Get-Item $mp4).LastWriteTime = (Get-Date).AddMinutes(-30)
(Get-Item $gif).LastWriteTime = (Get-Date).AddMinutes(-10)
(Get-Item $png).LastWriteTime = (Get-Date).AddMinutes(-1)
for ($k = 1; $k -le 7; $k++) {  # older ones, so the grid scrolls
    $old = Join-Path $shots "Older $k.png"
    Copy-Item $png $old
    (Get-Item $old).LastWriteTime = (Get-Date).AddHours(-$k)
}

$ini = Join-Path $dir "settings.ini"
@"
[Screenshot]
Folder=$shots
[Gif]
Folder=$gifs
[Video]
Folder=$vids
"@ | Out-File -Encoding Unicode $ini

$saved = $null
try { $saved = Get-Clipboard -Raw } catch {}
Remove-Item $log -ErrorAction SilentlyContinue
Start-Process $Exe
Start-Sleep -Seconds 2

function Open-Recent {
    & $Exe --recent
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 100
        $h = [W]::FindWindow("CaniveteRecent", [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { Start-Sleep -Milliseconds 800; return $h }
    }
    return [IntPtr]::Zero
}
function Click($h, [int]$x, [int]$y) {
    [void][W]::SendMessage($h, 0x0200, [IntPtr]0, (Pt $x $y))   # WM_MOUSEMOVE
    [void][W]::SendMessage($h, 0x0201, [IntPtr]1, (Pt $x $y))   # WM_LBUTTONDOWN
    [void][W]::SendMessage($h, 0x0202, [IntPtr]0, (Pt $x $y))   # WM_LBUTTONUP
    Start-Sleep -Milliseconds 400
}

$h = Open-Recent
Check ($h -ne [IntPtr]::Zero) "recent window opens"
$line = (Select-String -Path $log -Pattern "Recent shown" | Select-Object -Last 1).Line
Check ($line -match "10 items, dpi (\d+), tile0 (-?\d+),(-?\d+)-(-?\d+),(-?\d+) copy0 (-?\d+),(-?\d+)-(-?\d+),(-?\d+)") "grid has the 10 captures: $line"
$dpi = [int]$Matches[1]
$t = [int[]]$Matches[2..5]; $c = [int[]]$Matches[6..9]
$stride = ($t[2] - $t[0]) + [math]::Round(8 * $dpi / 96)   # tile width + gap
$cx = [int](($c[0] + $c[2]) / 2); $cy = [int](($c[1] + $c[3]) / 2)
Check (($t[2] - $t[0]) -ge [math]::Round(160 * $dpi / 96)) "tiles are big ($($t[2] - $t[0]) px wide at dpi $dpi)"

# Looks: nothing hovered, then a tile under the mouse (its copy button shows). The real mouse isn't over the
# hidden window, so hover ends at once (WM_MOUSELEAVE); a button held down on the tile shows the same look.
[W]::Capture($h, (Join-Path $Out "recent_idle.png"))
[void][W]::SendMessage($h, 0x0201, [IntPtr]1, (Pt ([int](($t[0] + $t[2]) / 2)) ([int](($t[1] + $t[3]) / 2))))
Start-Sleep -Milliseconds 300
[W]::Capture($h, (Join-Path $Out "recent_hover_tile.png"))
[void][W]::SendMessage($h, 0x0202, [IntPtr]0, (Pt 5 5))  # let go on the title: nothing happens
Start-Sleep -Milliseconds 200
Check ([W]::IsWindowVisible($h)) "pressing a tile and letting go elsewhere does nothing"

# Copy: the screenshot as a picture.
[System.Windows.Forms.Clipboard]::Clear()
Click $h $cx $cy
[W]::Capture($h, (Join-Path $Out "recent_copied.png"))
Check ([System.Windows.Forms.Clipboard]::ContainsImage()) "screenshot copied as a picture"
$img = [System.Windows.Forms.Clipboard]::GetImage()
Check ($img -and $img.Width -eq 900 -and $img.Height -eq 560) "picture is the full screenshot ($($img.Width)x$($img.Height))"
Check ([W]::IsWindowVisible($h)) "window stays open after copying"

# Copy: the GIF and the video as files.
foreach ($k in @(@{ i = 1; f = $gif; n = "GIF" }, @{ i = 2; f = $mp4; n = "video" })) {
    [System.Windows.Forms.Clipboard]::Clear()
    Click $h ($cx + $k.i * $stride) $cy
    $files = [System.Windows.Forms.Clipboard]::GetFileDropList()
    Check ($files.Count -eq 1 -and $files[0] -eq $k.f) "$($k.n) copied as the file ($($files -join ', '))"
}

# Open: a click on the tile (not the button) opens it and closes the window.
Click $h ([int](($t[0] + $t[2]) / 2)) ([int]($t[3] - 10))
$opened = (Select-String -Path $log -SimpleMatch -Pattern "Recent: open" | Select-Object -Last 1).Line
Check ($opened -like "*$png") "click opens the screenshot ($opened)"
Check (-not [W]::IsWindowVisible($h)) "window closes after opening"
$h = Open-Recent
Click $h ([int](($t[0] + $t[2]) / 2 + 2 * $stride)) ([int](($t[1] + $t[3]) / 2))
$opened = (Select-String -Path $log -SimpleMatch -Pattern "Recent: open" | Select-Object -Last 1).Line
Check ($opened -like "*$mp4") "click opens the video ($opened)"

Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe } | Stop-Process -Force
if ($saved) { Set-Clipboard -Value $saved } else { [System.Windows.Forms.Clipboard]::Clear() }
Remove-Item $ini, $data -Recurse -Force -ErrorAction SilentlyContinue
if ($script:fails -eq 0) { "PASS" } else { "FAIL ($script:fails)" }
exit $script:fails
