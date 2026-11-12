# Runs a test command on a hidden Windows desktop, so no window shows up on screen while you work.
# Canivete copies started from it run in test mode (CANIVETE_TEST): their own settings and log in
# %TEMP%\CaniveteTest, no tray icon, hotkeys or Explorer entries, and they don't talk to the real copy.
# Windows on that desktop can still be found, sent messages and captured with PrintWindow.
#
#   powershell -ExecutionPolicy Bypass -File tools\hidden_test.ps1 "powershell -ExecutionPolicy Bypass -File test.ps1 -X 1"
param([Parameter(Mandatory)][string]$Command, [int]$TimeoutSec = 300)

Add-Type @"
using System; using System.Runtime.InteropServices;
public static class HiddenDesk {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct SI {
    public int cb; public string r, desktop, title; public int x, y, w, h, cx, cy, fill, flags; public short show, r2;
    public IntPtr r3, hin, hout, herr; }
  [StructLayout(LayoutKind.Sequential)] public struct PI { public IntPtr hProcess, hThread; public int pid, tid; }
  [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr CreateDesktop(string name, IntPtr dev, IntPtr mode, int flags, uint access, IntPtr sa);
  [DllImport("user32.dll")] public static extern bool CloseDesktop(IntPtr d);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern bool CreateProcess(string app, string cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags,
                                          IntPtr env, string dir, ref SI si, out PI pi);
  [DllImport("kernel32.dll")] public static extern uint WaitForSingleObject(IntPtr h, uint ms);
  [DllImport("kernel32.dll")] public static extern bool GetExitCodeProcess(IntPtr h, out uint code);
  [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
}
"@

# A shell outside the user's desktop session (session 0: some tool shells, services) can't make a working
# desktop: programs that load user32 die with 0xC0000142 and print nothing. Then run this same script in the
# signed-in user's session through a one-shot scheduled task (no window, deleted afterwards) and relay its output.
if (-not $env:CANIVETE_HT_RELAY) {
  Add-Type -Name Wts -Namespace HT -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint WTSGetActiveConsoleSessionId();'
  $active = [HT.Wts]::WTSGetActiveConsoleSessionId()
  if ($active -ne 0xFFFFFFFF -and (Get-Process -Id $PID).SessionId -ne $active) {
    $work = Join-Path $env:TEMP ("ht_relay_" + [guid]::NewGuid().ToString("N").Substring(0, 8))
    New-Item -ItemType Directory -Force $work | Out-Null
    $inner = Join-Path $work "run.ps1"
    $res = Join-Path $work "result.txt"
    $code = Join-Path $work "code.txt"
    $cmdFile = Join-Path $work "cmd.txt"
    Set-Content -Path $cmdFile -Value $Command -Encoding UTF8
    $body = '$env:CANIVETE_HT_RELAY = "1"; Set-Location -LiteralPath ''' + (Get-Location).Path + '''; ' +
            '$c = (Get-Content -LiteralPath ''' + $cmdFile + ''' -Raw -Encoding UTF8).TrimEnd(); ' +
            '& powershell -NoProfile -ExecutionPolicy Bypass -File ''' + $PSCommandPath + ''' $c -TimeoutSec ' + $TimeoutSec +
            ' *> ''' + $res + '''; Set-Content -Path ''' + $code + ''' -Value $LASTEXITCODE'
    Set-Content -Path $inner -Value $body -Encoding UTF8
    $name = "CaniveteHiddenTest-" + [guid]::NewGuid().ToString("N").Substring(0, 8)
    $user = [Security.Principal.WindowsIdentity]::GetCurrent().Name  # (the domain variable is wrong in session 0)
    $act = New-ScheduledTaskAction -Execute "powershell.exe" -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$inner`""
    $prin = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds ($TimeoutSec + 120))
    Register-ScheduledTask -TaskName $name -Action $act -Principal $prin -Settings $set -Force | Out-Null
    try {
      Start-ScheduledTask -TaskName $name
      $deadline = (Get-Date).AddSeconds($TimeoutSec + 60)
      while (-not (Test-Path $code) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
    } finally {
      Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue
    }
    if (-not (Test-Path $code)) { "TIMED OUT waiting for the relayed run"; exit 1 }
    if (Test-Path $res) { Get-Content $res }
    $rc = [int](Get-Content $code -Raw).Trim()
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
    exit $rc
  }
}
$testDir = Join-Path $env:TEMP "CaniveteTest"
New-Item -ItemType Directory -Force $testDir | Out-Null
$env:CANIVETE_TEST = $testDir
$out = Join-Path $testDir "hidden_test_output.txt"
Remove-Item $out -ErrorAction SilentlyContinue

$before = @(Get-Process Canivete -ErrorAction SilentlyContinue | ForEach-Object Id)
$desk = [HiddenDesk]::CreateDesktop("CaniveteTest", [IntPtr]::Zero, [IntPtr]::Zero, 0, 0x01FF, [IntPtr]::Zero)
if ($desk -eq [IntPtr]::Zero) { "CreateDesktop failed"; exit 1 }
$si = New-Object HiddenDesk+SI
$si.cb = [Runtime.InteropServices.Marshal]::SizeOf($si)
$si.desktop = "WinSta0\CaniveteTest"
$pi = New-Object HiddenDesk+PI
$cmdLine = "cmd.exe /s /c `"($Command) > `"$out`" 2>&1`""
if (-not [HiddenDesk]::CreateProcess([NullString]::Value, $cmdLine, [IntPtr]::Zero, [IntPtr]::Zero, $false, 0x08000000,
                                     [IntPtr]::Zero, (Get-Location).Path, [ref]$si, [ref]$pi)) {
  "CreateProcess failed: " + [Runtime.InteropServices.Marshal]::GetLastWin32Error(); exit 1
}
$timedOut = [HiddenDesk]::WaitForSingleObject($pi.hProcess, [uint32]($TimeoutSec * 1000)) -ne 0
$code = 0; [HiddenDesk]::GetExitCodeProcess($pi.hProcess, [ref]$code) | Out-Null
[HiddenDesk]::CloseHandle($pi.hProcess) | Out-Null; [HiddenDesk]::CloseHandle($pi.hThread) | Out-Null

# Close test copies of Canivete left running (never the real one, which was running before).
Get-Process Canivete -ErrorAction SilentlyContinue | Where-Object { $before -notcontains $_.Id } | Stop-Process -Force
[HiddenDesk]::CloseDesktop($desk) | Out-Null

if (Test-Path $out) { Get-Content $out }
if ($timedOut) { "TIMED OUT after $TimeoutSec s"; exit 1 }
exit $code
