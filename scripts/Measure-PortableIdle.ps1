[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [switch]$MeasureActivation
)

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
    [DllImport("dwmapi")] static extern int DwmFlush();
    [DllImport("user32")] static extern int GetSystemMetrics(int index);
    [DllImport("user32")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr awareness);
    [DllImport("user32", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp, uint flags, uint ms, out IntPtr result);
    public static IntPtr Window(string cls, uint pid, bool visible) {
        IntPtr hwnd=IntPtr.Zero;
        while ((hwnd=FindWindowEx(IntPtr.Zero,hwnd,cls,null))!=IntPtr.Zero) {
            uint owner; GetWindowThreadProcessId(hwnd,out owner);
            if (owner==pid && (!visible || IsWindowVisible(hwnd))) return hwnd;
        }
        return IntPtr.Zero;
    }

    // Post the default region hotkey directly to this portable's tray window.
    // A disabled or remapped shortcut is an error. Never inject system input.
    public static double Capture(uint pid) {
        var tray = Window("WSnip.TrayHost", pid, false);
        if (tray == IntPtr.Zero || Window("WSnip.Selection", pid, false) != IntPtr.Zero)
            throw new InvalidOperationException("Expected an idle tray with no selection.");
        var watch = System.Diagnostics.Stopwatch.StartNew();
        if (!PostMessage(tray, 0x0312, (IntPtr)100, (IntPtr)(('A' << 16) | 3)))
            throw new InvalidOperationException("Could not post the region hotkey.");
        IntPtr overlay;
        while ((overlay = Window("WSnip.Selection", pid, true)) == IntPtr.Zero) {
            if (watch.ElapsedMilliseconds > 5000)
                throw new TimeoutException("No selection. Check that Ctrl+Alt+A is registered and enabled.");
            System.Threading.Thread.Sleep(1);
        }
        // Let the UI thread finish showing the selection and wait for composition.
        IntPtr ignored;
        if (SendMessageTimeout(overlay, 0, IntPtr.Zero, IntPtr.Zero, 2, 5000, out ignored) == IntPtr.Zero || DwmFlush() < 0)
            throw new TimeoutException("The selection did not respond or DWM was unavailable.");
        double elapsed = watch.Elapsed.TotalMilliseconds;
        if (!PostMessage(overlay, 0x10, IntPtr.Zero, IntPtr.Zero))
            throw new InvalidOperationException("Could not dismiss the selection.");
        watch.Restart();
        while (Window("WSnip.Selection", pid, false) != IntPtr.Zero) {
            if (watch.ElapsedMilliseconds > 5000) throw new TimeoutException("The selection was not destroyed.");
            System.Threading.Thread.Sleep(1);
        }
        System.Threading.Thread.Sleep(50);
        return elapsed;
    }
    public static string DesktopSize() {
        var previous = SetThreadDpiAwarenessContext((IntPtr)(-4));
        if (previous == IntPtr.Zero) throw new InvalidOperationException("Unknown desktop DPI.");
        try { return GetSystemMetrics(78) + "x" + GetSystemMetrics(79); }
        finally { SetThreadDpiAwarenessContext(previous); }
    }
}
'@
$app = Start-Process $exe -ArgumentList '--tray' -PassThru
$sampleClock = [Diagnostics.Stopwatch]::StartNew()
function Get-PortableSnapshot([string]$stage) {
    $app.Refresh()
    if ($app.HasExited) { throw "The portable exited at $stage." }
    $counter = Get-CimInstance Win32_PerfRawData_PerfProc_Process -Filter "IDProcess=$($app.Id)"
    if (-not $counter -or $counter.WorkingSetPrivate -le 0) { throw 'Missing private working set.' }
    $row = [ordered]@{
        stage = $stage
        privateWorkingSetBytes = [long]$counter.WorkingSetPrivate
        workingSetBytes = $app.WorkingSet64
        privateCommitBytes = $app.PrivateMemorySize64
        cpuMs = $app.TotalProcessorTime.TotalMilliseconds
        atMs = $sampleClock.ElapsedMilliseconds
        handles = $app.HandleCount
        userObjects = [TrayProbe]::GetGuiResources($app.Handle,1)
        gdiObjects = [TrayProbe]::GetGuiResources($app.Handle,0)
    }
    Write-Host ('WSnip sample=' + ($row | ConvertTo-Json -Compress))
    return $row
}
function Write-PortableInterval([string]$name, $before, $after) {
    $interval = [ordered]@{
        stage = $name
        elapsedMs = $after.atMs - $before.atMs
        cpuMs = $after.cpuMs - $before.cpuMs
        privateWorkingSetDeltaBytes = $after.privateWorkingSetBytes - $before.privateWorkingSetBytes
        privateCommitDeltaBytes = $after.privateCommitBytes - $before.privateCommitBytes
    }
    Write-Host ('WSnip interval=' + ($interval | ConvertTo-Json -Compress))
}
try {
    Start-Sleep -Seconds 2
    if ([TrayProbe]::Window('WSnip.TrayHost',$app.Id,$false) -eq [IntPtr]::Zero) { throw 'Missing tray host.' }
    $before = Get-PortableSnapshot 'before-idle'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds 24
    $clock.Stop()
    $initial = Get-PortableSnapshot 'after-idle'
    Write-PortableInterval 'fresh-tray' $before $initial
    Write-Host "WSnip idleMs=$($clock.ElapsedMilliseconds)"
    if ($MeasureActivation) {
        $first = [TrayProbe]::Capture($app.Id)
        $null = Get-PortableSnapshot 'after-first-hotkey'
        $repeats = @(for ($i=0; $i -lt 20; ++$i) { [TrayProbe]::Capture($app.Id) })
        [array]::Sort($repeats)
        $timing = [ordered]@{
            desktop = [TrayProbe]::DesktopSize()
            firstMs = [Math]::Round($first, 1)
            repeats = $repeats.Count
            medianMs = [Math]::Round(($repeats[9] + $repeats[10]) / 2, 1)
            p95Ms = [Math]::Round($repeats[18], 1)
        }
        Write-Host ('WSnip hotkeyMessageToDwmFlush=' + ($timing | ConvertTo-Json -Compress))
        $null = Get-PortableSnapshot 'after-repeated-hotkeys'
    }
    for ($i=0; $i -lt 5; ++$i) {
        $client = Start-Process $exe -ArgumentList '--scroll' -PassThru
        if (-not $client.WaitForExit(4000)) { throw 'The secondary invocation did not return.' }
        $clock.Restart()
        do { $overlay=[TrayProbe]::Window('WSnip.Selection',$app.Id,$true); if ($overlay -ne [IntPtr]::Zero) { break }; Start-Sleep -Milliseconds 25 } while ($clock.ElapsedMilliseconds -lt 5000)
        if ($overlay -eq [IntPtr]::Zero) { throw 'The primary process did not present the selection window.' }
        if (-not [TrayProbe]::PostMessage($overlay,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) { throw 'Could not close the selection.' }
        $clock.Restart()
        while ([TrayProbe]::Window('WSnip.Selection',$app.Id,$false) -ne [IntPtr]::Zero) {
            if ($clock.ElapsedMilliseconds -ge 5000) { throw 'The selection stayed open.' }
            Start-Sleep -Milliseconds 25
        }
    }
    # Keep the existing 30-second sample comparable to earlier builds.
    # Time spent releasing graphics resources belongs to the cooldown.
    $closed = Get-PortableSnapshot 'after-five-scroll-selections'
    Start-Sleep -Seconds 30
    $settled = Get-PortableSnapshot 'after-use-idle'
    Write-PortableInterval 'cooldown' $closed $settled
    Start-Sleep -Seconds 24
    $rested = Get-PortableSnapshot 'after-use-rest'
    Write-PortableInterval 'used-tray' $settled $rested
    Write-Host 'WSnip command-line scrolling selection rounds=5'
} finally {
    $tray=[TrayProbe]::Window('WSnip.TrayHost',$app.Id,$false)
    if ($tray -ne [IntPtr]::Zero) { [TrayProbe]::PostMessage($tray,0x10,[IntPtr]::Zero,[IntPtr]::Zero) | Out-Null }
    if (-not $app.HasExited -and -not $app.WaitForExit(2000)) { $app.Kill() }
}
