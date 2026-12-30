# Converting a video that is already saved: the convert button in Recent captures and the tray menu's
# "Convert video…" open the save window on the file; the original is never touched. Run it on the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_convert.ps1"
# Needs ffmpeg / ffprobe. Uses the clipboard (restores text that was on it). Prints PASS/FAIL lines; the exit
# code is the number of failures. Window pictures go to -Out (test_out\).
param([string]$Exe = (Join-Path $PSScriptRoot "..\build\Release\Canivete.exe"),
      [string]$Out = (Join-Path $PSScriptRoot "..\test_out"), [string]$Theme = "light")

$ErrorActionPreference = "Stop"
$dir = $env:CANIVETE_TEST
if (-not $dir) { "CANIVETE_TEST is not set: run this through hidden_test.ps1"; exit 1 }
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $dir "logs\canivete.log"
$script:fails = 0
function Check($ok, [string]$what) { if ($ok) { "PASS $what" } else { "FAIL $what"; $script:fails++ } }

Add-Type -AssemblyName System.Windows.Forms
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Runtime.InteropServices; using System.Drawing; using System.Drawing.Imaging;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr p, IntPtr a, string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, string l);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public static void Capture(IntPtr h, string file) {
    SetThreadDpiAwarenessContext((IntPtr)(-4));
    RECT r; GetWindowRect(h, out r);
    using (var b = new Bitmap(r.r - r.l, r.b - r.t)) {
      using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(file, ImageFormat.Png);
    }
  }
}
"@
function Pt([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }
function Until([scriptblock]$what, [int]$sec) {
    $end = (Get-Date).AddSeconds($sec)
    do { $r = & $what; if ($r) { return $r }; Start-Sleep -Milliseconds 150 } while ((Get-Date) -lt $end)
    return $null
}
function LastLog([string]$p) { (Select-String -Path $log -Pattern $p -Encoding UTF8 | Select-Object -Last 1).Line }
function Probe([string]$f) {
    $j = (& ffprobe -v error -show_streams -show_format -of json $f | Out-String | ConvertFrom-Json)
    $v = $j.streams | Where-Object codec_type -eq "video" | Select-Object -First 1
    $a = $j.streams | Where-Object codec_type -eq "audio" | Select-Object -First 1
    $rot = ($v.side_data_list | Where-Object { $null -ne $_.rotation } | Select-Object -First 1).rotation
    [pscustomobject]@{ w = [int]$v.width; h = [int]$v.height; sec = [double]$j.format.duration; sound = [bool]$a
                       bytes = (Get-Item -LiteralPath $f).Length; rot = [int]$rot }
}

$data = Join-Path $dir "convert_data"
Remove-Item $data -Recurse -Force -ErrorAction SilentlyContinue
$vids = (New-Item -ItemType Directory -Force (Join-Path $data "videos")).FullName
New-Item -ItemType Directory -Force (Join-Path $data "shots"), (Join-Path $data "gifs") | Out-Null
$ff = @("-v", "error", "-y", "-threads", "8")
# Colors marked as in Canivete's own recordings: those take the fast way (NV12). The odd-sized one goes through RGB.
$tag = @("-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv")
# Over Discord's limit: noise on top of a moving picture, with a tone.
$big = Join-Path $vids "My clip.mp4"
& ffmpeg @ff -f lavfi -i "testsrc2=s=1280x720:r=30:d=10,noise=alls=30:allf=t" -f lavfi -i "sine=440:d=10" -c:v libx264 -preset ultrafast -b:v 30M -minrate 30M -bufsize 30M -pix_fmt yuv420p @tag -c:a aac $big
# A phone-like video: stored lying down, shown upright; one with an odd size,
# and one in a format Windows can't decode.
$tmp = Join-Path $data "t.mp4"
& ffmpeg @ff -f lavfi -i "testsrc2=s=640x360:r=30:d=3" -c:v libx264 -pix_fmt yuv420p @tag $tmp
$phone = Join-Path $vids "Phone.mp4"
& ffmpeg @ff -display_rotation 90 -i $tmp -c copy $phone
$odd = Join-Path $vids "Odd.mp4"
& ffmpeg @ff -f lavfi -i "testsrc2=s=641x361:r=30:d=3" -c:v mpeg4 -q:v 4 $odd
$no = Join-Path $vids "Undecodable.mp4"
& ffmpeg @ff -f lavfi -i "testsrc2=s=640x360:r=30:d=1" -c:v libx264 -pix_fmt yuv444p -profile:v high444 $no
$bad = Join-Path $vids "Broken.mp4"
[IO.File]::WriteAllBytes($bad, [byte[]](1..64))
# Over a minute: the timeline jumps from keyframe to keyframe instead of reading it all.
$long = Join-Path $vids "Long.mp4"
& ffmpeg @ff -f lavfi -i "testsrc2=s=1280x720:r=30:d=150" -f lavfi -i "sine=440:d=150" -c:v libx264 -preset ultrafast -g 60 -b:v 4M -minrate 4M -bufsize 4M -pix_fmt yuv420p @tag -c:a aac $long
$k = 0
foreach ($f in $big, $phone, $odd, $bad, $no, $long) { (Get-Item $f).LastWriteTime = (Get-Date).AddMinutes(-(++$k)) }  # tiles 0..5
$hash = @{}
foreach ($f in $big, $phone, $odd, $bad, $no, $long) { $hash[$f] = (Get-FileHash $f).Hash }

$ini = Join-Path $dir "settings.ini"
@"
[General]
CheckUpdates=0
Theme=$Theme
[Maintenance]
DailyCheck=0
[Screenshot]
Folder=$data\shots
[Gif]
Folder=$data\gifs
[Video]
Folder=$vids
Preset=smallest
"@ | Out-File -Encoding Unicode $ini
$saved = $null
try { $saved = Get-Clipboard -Raw } catch {}
Remove-Item $log -ErrorAction SilentlyContinue
Start-Process $Exe
Start-Sleep -Seconds 2

# Presses the convert button of a tile in Recent captures.
function ConvertTile([int]$tile, [string]$grab = "") {
    Start-Sleep -Milliseconds 600   # asked for right after it closed, the window stays closed
    & $Exe --recent
    $h = Until { $x = [W]::FindWindow("CaniveteRecent", [NullString]::Value); if ($x -ne [IntPtr]::Zero -and [W]::IsWindowVisible($x)) { $x } } 5
    if (-not $h) { return $false }
    Start-Sleep -Milliseconds 700
    if ((LastLog "Recent shown") -notmatch "dpi (\d+), tile0 (-?\d+),(-?\d+)-(-?\d+),(-?\d+) copy0 (-?\d+),(-?\d+)-(-?\d+),(-?\d+)") { return $false }
    $dpi = [int]$Matches[1]; $t = [int[]]$Matches[2..5]; $c = [int[]]$Matches[6..9]
    $x = [int](($c[0] + $c[2]) / 2) - ($c[2] - $c[0]) - [math]::Round(4 * $dpi / 96)
    $x += ($tile % 3) * (($t[2] - $t[0]) + [math]::Round(8 * $dpi / 96))
    $y = [int](($c[1] + $c[3]) / 2) + [math]::Floor($tile / 3) * (($t[3] - $t[1]) + [math]::Round(8 * $dpi / 96))
    [void][W]::SendMessage($h, 0x0201, [IntPtr]1, (Pt $x $y))
    if ($grab) { Start-Sleep -Milliseconds 300; [W]::Capture($h, $grab) }
    [void][W]::SendMessage($h, 0x0202, [IntPtr]0, (Pt $x $y))
    return $true
}
function SaveWnd { Until { $x = [W]::FindWindow("CaniveteGifSave", [NullString]::Value); if ($x -ne [IntPtr]::Zero -and [W]::IsWindowVisible($x)) { $x } } 10 }
function On($save, [int]$id) { [W]::IsWindowEnabled([W]::GetDlgItem($save, $id)) }
# Waits until a choice is really made (its button can be pressed before that), going by the log since the window opened.
function Ready($save, [int]$id) {
    $name = @{ 110 = "Video smallest:"; 111 = "Video balanced:"; 112 = "Video best:"; 113 = "Discord:" }[$id]
    Until {
        $all = @(Get-Content $log -Encoding UTF8)
        $from = [Array]::FindLastIndex([string[]]$all, [Predicate[string]]{ param($l) $l -match "  Convert: " })
        @($all[$from..($all.Count - 1)] -match $name).Count -gt 0
    } 60 | Out-Null
    On $save $id
}
function Press($save, [int]$id) { [void][W]::PostMessage($save, 0x111, [IntPtr]$id, [IntPtr]::Zero); Until { -not [W]::IsWindow($save) } 20 }

try {
    # ---- 1. A video too big for Discord, from Recent captures; Enter takes "For Discord" -----------
    $src = Probe $big
    Check ($src.bytes -gt 20e6) "the test video is over the limit ($($src.bytes) bytes)"
    Check (ConvertTile 0 (Join-Path $Out "convert_recent_$Theme.png")) "convert button pressed"
    $save = SaveWnd
    Check $save "save window opens on the saved video"
    Check ((On $save 110) -and (On $save 111) -and (On $save 113) -and -not (LastLog "Discord:")) "buttons can be pressed at once, nothing is made yet"
    Check (Ready $save 113) "Discord copy is made"
    [void](Ready $save 110); [void](Ready $save 111)
    Check (-not [W]::IsWindowEnabled([W]::GetDlgItem($save, 112))) "'as it is' can't be picked: it is the file itself"
    Start-Sleep -Milliseconds 500
    [W]::Capture($save, (Join-Path $Out "convert_window_$Theme.png"))
    Check (Press $save 1) "Enter saves"
    $made = Join-Path $vids "My clip (Discord).mp4"
    Check (Test-Path -LiteralPath $made) "the copy is next to the original, named after it"
    $m = Probe $made
    Check ($m.bytes -lt 20e6 -and [math]::Abs($m.sec - 10) -lt 0.2 -and $m.sound) "under 20 MB, whole length, with sound ($($m.bytes) bytes, $($m.sec) s, $($m.w)x$($m.h))"
    $files = [System.Windows.Forms.Clipboard]::GetFileDropList()
    Check ($files.Count -eq 1 -and $files[0] -eq $made) "the copy is on the clipboard"
    Check ((Get-Content $ini -Raw) -match "Preset=smallest") "the choice for new recordings stays"
    (Get-Item -LiteralPath $made).LastWriteTime = (Get-Date).AddHours(-5)  # keep the tiles in place

    # ---- 2. The menu's file picker; trimmed; a second copy gets its own name ----------------------
    Copy-Item -LiteralPath $made (Join-Path $vids "My clip (balanced).mp4")
    (Get-Item -LiteralPath (Join-Path $vids "My clip (balanced).mp4")).LastWriteTime = (Get-Date).AddHours(-6)
    Get-Process Canivete | Where-Object { $_.Path -eq $Exe } | ForEach-Object { $_.Kill(); [void]$_.WaitForExit(15000) }  # only one can run
    $env:CANIVETE_REC_TRIM = "2000,5000"
    Start-Process $Exe
    $main = Until { $x = [W]::FindWindow("CaniveteMain", [NullString]::Value); if ($x -ne [IntPtr]::Zero) { $x } } 30
    Start-Sleep -Seconds 1
    [void][W]::PostMessage($main, 0x111, [IntPtr]114, [IntPtr]::Zero)   # tray menu: Convert video…
    $dlg = Until { $x = [W]::FindWindow("#32770", "Video to convert"); if ($x -ne [IntPtr]::Zero -and [W]::IsWindowVisible($x)) { $x } } 15
    Check $dlg "file picker opens"
    Start-Sleep -Seconds 1
    $edit = [W]::GetDlgItem($dlg, 1148)
    foreach ($c in "ComboBox", "Edit") { $n = [W]::FindWindowEx($edit, [IntPtr]::Zero, $c, [NullString]::Value); if ($n -ne [IntPtr]::Zero) { $edit = $n } }
    [void][W]::SendMessage($edit, 0x000C, [IntPtr]0, $big)
    [void][W]::PostMessage($dlg, 0x111, [IntPtr]1, [IntPtr]::Zero)
    $save = SaveWnd
    Check $save "save window opens on the picked video"
    Check (Ready $save 111) "balanced copy is made"
    Check (Ready $save 112) "cut, 'best quality' can be picked"
    Start-Sleep -Milliseconds 500
    [W]::Capture($save, (Join-Path $Out "convert_trim_$Theme.png"))
    Check (Press $save 111) "saved"
    $m = Probe (Join-Path $vids "My clip (balanced) (2).mp4")
    Check ([math]::Abs($m.sec - 3) -lt 0.15 -and $m.sound) "cut to 3 s, nothing overwritten ($($m.sec) s)"
    (Get-Item -LiteralPath (Join-Path $vids "My clip (balanced) (2).mp4")).LastWriteTime = (Get-Date).AddHours(-7)
    Remove-Item Env:CANIVETE_REC_TRIM
    Get-Process Canivete | Where-Object { $_.Path -eq $Exe } | ForEach-Object { $_.Kill(); [void]$_.WaitForExit(15000) }  # only one can run
    Start-Process $Exe
    Start-Sleep -Seconds 2

    # ---- 3. A phone video stays upright, an odd size works ---------------------------------------
    [void](ConvertTile 1)
    $save = SaveWnd
    Check (Ready $save 113) "phone video converts"
    Start-Sleep -Milliseconds 500
    [W]::Capture($save, (Join-Path $Out "convert_phone_$Theme.png"))
    Check (Press $save 113) "phone copy saved"
    $made = Join-Path $vids "Phone (Discord).mp4"
    $o = Probe $phone; $m = Probe $made
    Check ($m.rot -eq $o.rot -and $m.rot -ne 0) "phone copy is turned like the original ($($m.rot), $($o.rot))"
    Check ($m.bytes -eq $o.bytes) "a video that already fits is copied as it is ($($o.bytes) -> $($m.bytes) bytes)"
    (Get-Item -LiteralPath $made).LastWriteTime = (Get-Date).AddHours(-8)
    [void](ConvertTile 2)
    $save = SaveWnd
    Check (Ready $save 113) "odd-sized video converts ($(LastLog 'Odd.mp4'))"
    # ---- 4. Cancel leaves everything as it was ---------------------------------------------------
    $before = @(Get-ChildItem $vids).Count
    Check (Press $save 120) "Cancel closes the window without asking"
    [void](ConvertTile 0)
    $save = SaveWnd
    [void][W]::PostMessage($save, 0x111, [IntPtr]111, [IntPtr]::Zero)
    Check (Press $save 120) "Cancel also works after picking one that isn't ready"
    Check (@(Get-ChildItem $vids).Count -eq $before) "Cancel saves nothing"

    # ---- 5. A broken file and one that can't be decoded -----------------------------------
    [void](ConvertTile 3)
    Check (Until { LastLog "Broken.mp4 can't be used" } 5) "a broken file is refused with a notice"
    [void](ConvertTile 4)
    Check (Until { LastLog "Undecodable.mp4 can't be used" } 5) "a file Windows can't decode is refused with a notice"
    # ---- 6. A video over a minute, and closing the app while converting ---------------------------
    [void](ConvertTile 5)
    $save = SaveWnd
    $line = Until { $l = LastLog "Timeline:"; if ($l -and (LastLog "Long.mp4|Timeline:") -eq $l) { $l } } 30
    Check ($line -match "Timeline: (\d+) pictures to (\d+) ms" -and [int]$Matches[1] -ge 60 -and [int]$Matches[2] -gt 140000) "long video: timeline filled to the end ($line)"
    [W]::Capture($save, (Join-Path $Out "convert_long_$Theme.png"))
    $t0 = Get-Date
    [void][W]::PostMessage($save, 0x111, [IntPtr]113, [IntPtr]::Zero)   # picked long before it is ready
    Start-Sleep -Milliseconds 900
    [W]::Capture($save, (Join-Path $Out "convert_picked_$Theme.png"))
    Check ((LastLog "Picked before it was ready: discord") -and -not (On $save 110) -and -not (On $save 113)) "picked early: the buttons go off while it is made"
    [void][W]::PostMessage($save, 0x111, [IntPtr]110, [IntPtr]::Zero)   # ignored
    [void][W]::PostMessage($save, 0x111, [IntPtr]1, [IntPtr]::Zero)     # a second Enter too
    Check (Until { -not [W]::IsWindow($save) } 90) "picked early: saved by itself ($([int]((Get-Date) - $t0).TotalSeconds) s)"
    Check (-not (Test-Path -LiteralPath (Join-Path $vids "Long (smallest).mp4"))) "only the picked one is saved"
    $m = Probe (Join-Path $vids "Long (Discord).mp4")
    Check ($m.bytes -lt 20e6 -and [math]::Abs($m.sec - 150) -lt 0.3 -and $m.sound) "long video under 20 MB, whole length, with sound ($($m.bytes) bytes, $($m.sec) s)"
    Check ((LastLog "Fit:") -match "Fit: 100% size") "long video keeps its picture size ($(LastLog 'Fit:'))"
    (Get-Item -LiteralPath (Join-Path $vids "Long (Discord).mp4")).LastWriteTime = (Get-Date).AddHours(-9)
    [void](ConvertTile 0)
    $save = SaveWnd
    $main = [W]::FindWindow("CaniveteMain", [NullString]::Value)
    [void][W]::PostMessage($main, 0x111, [IntPtr]107, [IntPtr]::Zero)   # Exit, encoders still running
    Check (Until { -not (Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe }) } 20) "exit while converting"
    Check ((Select-String -Path $log -Pattern "read as NV12" -Encoding UTF8) -and (Select-String -Path $log -Pattern "read as RGB" -Encoding UTF8)) "both ways of reading were used"
    foreach ($f in $big, $phone, $odd, $bad, $no, $long) { Check ((Test-Path $f) -and (Get-FileHash $f).Hash -eq $hash[$f]) "original untouched: $(Split-Path $f -Leaf)" }
    $left = @(Get-ChildItem (Join-Path $dir "gif-temp") -Filter "vid-*" -ErrorAction SilentlyContinue)
    Check ($left.Count -eq 0) "no temp files left"
} finally {
    Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe } | ForEach-Object { $_.Kill(); [void]$_.WaitForExit(15000) }  # only one can run
    if ($saved) { Set-Clipboard -Value $saved } else { [System.Windows.Forms.Clipboard]::Clear() }
    Remove-Item $ini, $data -Recurse -Force -ErrorAction SilentlyContinue
}
if ($script:fails -eq 0) { "PASS" } else { "FAIL ($script:fails)" }
exit $script:fails
