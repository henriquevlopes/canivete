# Region selection: a drag with Shift held makes a perfect square; without Shift, a free rectangle.
# Run through the hidden desktop:
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File tools\test_square_select.ps1"
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\Release\Canivete.exe"
$log = Join-Path $env:CANIVETE_TEST "logs\canivete.log"
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
}
"@
function Pt([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }
$MK_LBUTTON = 1; $MK_SHIFT = 4

function Drag([int]$x0, [int]$y0, [int]$x1, [int]$y1, [bool]$shift) {
    & $exe --region
    $h = [IntPtr]::Zero
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 100
        $h = [W]::FindWindow("CaniveteOverlay", [NullString]::Value)
        if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { break }
    }
    if ($h -eq [IntPtr]::Zero) { "FAIL: overlay not found"; exit 1 }
    Start-Sleep -Milliseconds 300
    $mk = $MK_LBUTTON; if ($shift) { $mk = $mk -bor $MK_SHIFT }
    [void][W]::SendMessage($h, 0x0201, [IntPtr]$MK_LBUTTON, (Pt $x0 $y0))        # WM_LBUTTONDOWN
    [void][W]::SendMessage($h, 0x0200, [IntPtr]$mk, (Pt (($x0 + $x1) / 2) (($y0 + $y1) / 2)))  # WM_MOUSEMOVE
    [void][W]::SendMessage($h, 0x0200, [IntPtr]$mk, (Pt $x1 $y1))
    [void][W]::SendMessage($h, 0x0202, [IntPtr]0, (Pt $x1 $y1))                   # WM_LBUTTONUP
    Start-Sleep -Seconds 2
    (Select-String -Path $log -Pattern "Region capture \d+x\d+" | Select-Object -Last 1).Line
}

Remove-Item $log -ErrorAction SilentlyContinue
$env:CANIVETE_GRAB_FAKE = "1"
Start-Process $exe
Start-Sleep -Seconds 2
$ok = $true
$cases = @(
    @{ a = @(100, 100, 400, 250); s = $true;  want = "square" },  # wider than tall: square of the longer side
    @{ a = @(500, 400, 300, 100); s = $true;  want = "square" },  # up and left
    @{ a = @(100, 100, 400, 250); s = $false; want = "2:1" }   # no Shift: free rectangle
)
foreach ($c in $cases) {
    $got = Drag $c.a[0] $c.a[1] $c.a[2] $c.a[3] $c.s
    $pass = $false
    if ($got -match "capture (\d+)x(\d+)") {  # sizes follow the display scale, so check the shape
        $w = [int]$Matches[1]; $hh = [int]$Matches[2]
        $pass = if ($c.want -eq "square") { $w -eq $hh -and $w -gt 100 } else { [math]::Abs($w - 2 * $hh) -le 2 }
    }
    if (-not $pass) { $ok = $false }
    "{0} shift={1} want {2}: {3}" -f ($(if ($pass) { "PASS" } else { "FAIL" })), $c.s, $c.want, $got
}
Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe } | Stop-Process -Force
if ($ok) { "PASS"; exit 0 } else { "FAIL"; exit 1 }

