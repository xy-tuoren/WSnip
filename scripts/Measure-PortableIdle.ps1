[CmdletBinding()]
param([Parameter(Mandatory)][string]$Executable)

$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path -LiteralPath $Executable).Path
$bytes = [IO.File]::ReadAllBytes($exe)
$header = [BitConverter]::ToInt32($bytes, 0x3c)
$arch = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
$machines = @{ X64 = 0x8664; Arm64 = 0xaa64 }
if (-not $machines.ContainsKey($arch) -or [BitConverter]::ToUInt16($bytes, $header + 4) -ne $machines[$arch]) {
    throw 'Select the portable for the native Windows architecture.'
}
$os = Get-CimInstance Win32_OperatingSystem
if ([int]$os.BuildNumber -lt 22000) { throw 'This probe targets Windows 11.' }
$session = (Get-Process -Id $PID).SessionId
if (Get-Process WSnip -ErrorAction SilentlyContinue | Where-Object SessionId -eq $session) {
    throw 'Close WSnip in this session before measuring a fresh tray process.'
}
Write-Host "WSnip platform=$($os.Caption) build=$($os.BuildNumber) arch=$arch exeBytes=$($bytes.Length) sha256=$((Get-FileHash -LiteralPath $exe).Hash)"
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class TrayProbe {
    [DllImport("user32", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
    [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint process);
    [DllImport("user32")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32")] public static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32")] public static extern uint GetGuiResources(IntPtr process, uint flags);
    public static IntPtr Window(string cls, uint pid, bool visible) {
        IntPtr hwnd=IntPtr.Zero;
        while ((hwnd=FindWindowEx(IntPtr.Zero,hwnd,cls,null))!=IntPtr.Zero) {
            uint owner; GetWindowThreadProcessId(hwnd,out owner);
            if (owner==pid && (!visible || IsWindowVisible(hwnd))) return hwnd;
        }
        return IntPtr.Zero;
    }
}
'@
$app = Start-Process $exe -ArgumentList '--tray' -PassThru
function Snapshot([string]$stage) {
    $app.Refresh()
    if ($app.HasExited) { throw "The portable exited at $stage." }
    $counter = Get-CimInstance Win32_PerfRawData_PerfProc_Process -Filter "IDProcess=$($app.Id)"
    if (-not $counter -or $counter.WorkingSetPrivate -le 0) { throw 'Missing private working set.' }
    $row = [ordered]@{stage=$stage; privateWorkingSetBytes=[long]$counter.WorkingSetPrivate; workingSetBytes=$app.WorkingSet64; privateCommitBytes=$app.PrivateMemorySize64; cpuMs=$app.TotalProcessorTime.TotalMilliseconds; handles=$app.HandleCount; userObjects=[TrayProbe]::GetGuiResources($app.Handle,1); gdiObjects=[TrayProbe]::GetGuiResources($app.Handle,0)}
    Write-Host ('WSnip sample=' + ($row | ConvertTo-Json -Compress))
}
try {
    Start-Sleep -Seconds 2
    if ([TrayProbe]::Window('WSnip.TrayHost',$app.Id,$false) -eq [IntPtr]::Zero) { throw 'Missing tray host.' }
    Snapshot 'before-idle'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds 24
    $clock.Stop()
    Snapshot 'after-idle'
    Write-Host "WSnip idleMs=$($clock.ElapsedMilliseconds)"
    for ($i=0; $i -lt 5; ++$i) {
        $client = Start-Process $exe -ArgumentList '--scroll' -PassThru
        if (-not $client.WaitForExit(4000)) { throw 'The secondary invocation did not return.' }
        $clock.Restart()
        do { $overlay=[TrayProbe]::Window('WSnip.Selection',$app.Id,$true); if ($overlay -ne [IntPtr]::Zero) { break }; Start-Sleep -Milliseconds 25 } while ($clock.ElapsedMilliseconds -lt 5000)
        if ($overlay -eq [IntPtr]::Zero) { throw 'The primary process did not present the selection window.' }
        if (-not [TrayProbe]::PostMessage($overlay,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) { throw 'Could not close the selection.' }
        $clock.Restart()
        while ([TrayProbe]::Window('WSnip.Selection',$app.Id,$true) -ne [IntPtr]::Zero) {
            if ($clock.ElapsedMilliseconds -ge 5000) { throw 'The selection stayed open.' }
            Start-Sleep -Milliseconds 25
        }
    }
    Snapshot 'after-five-selections'
    Start-Sleep -Seconds 30
    Snapshot 'after-use-idle'
    Write-Host 'WSnip command-line scrolling selection rounds=5'
} finally {
    $tray=[TrayProbe]::Window('WSnip.TrayHost',$app.Id,$false)
    if ($tray -ne [IntPtr]::Zero) { [TrayProbe]::PostMessage($tray,0x10,[IntPtr]::Zero,[IntPtr]::Zero) | Out-Null }
    if (-not $app.HasExited -and -not $app.WaitForExit(2000)) { $app.Kill() }
}
