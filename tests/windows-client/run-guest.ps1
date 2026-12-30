$ErrorActionPreference = 'Stop'
# This script drives the input desktop. Refuse to run outside the newly
# installed test guest, including on the Windows build runner.
$drive = [IO.Path]::GetPathRoot($PSScriptRoot)
if ($env:COMPUTERNAME -ne 'WSnip-QA' -or $env:USERNAME -ne 'WSnipQA' -or
    [IO.DriveInfo]::new($drive).DriveType -ne 'CDRom' -or
    !(Test-Path -LiteralPath (Join-Path $PSScriptRoot 'boot-baseline'))) {
    throw 'Missing disposable Windows client guest'
}
$env:WSNIP_EVALUATION_DRIVE = $drive
$targetDpi = [int](Get-Content -LiteralPath (Join-Path $PSScriptRoot 'target-dpi.txt') -Raw)
if ($targetDpi -notin @(96, 144, 192)) { throw 'Unknown test DPI' }

$serial = [System.IO.Ports.SerialPort]::new('COM1', 115200)
$serial.Open()
function Write-Report([string] $line) { $serial.WriteLine($line) }

# Run each child from a foreground parent, as if the user launched a
# desktop program. Keep Explorer and the compositor on the Default desktop.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class TestInput {
    [StructLayout(LayoutKind.Sequential)] struct HC { public uint size, flags; public IntPtr scheme; }
    [DllImport("user32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern bool SystemParametersInfo(uint action,uint size,ref HC data,uint notify);
    [DllImport("user32.dll")] public static extern uint GetSysColor(int which);
    static HC ReadContrast() {
        HC data = new HC(); data.size = (uint)Marshal.SizeOf(data);
        if (!SystemParametersInfo(0x42,data.size,ref data,0))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        return data;
    }
    public static bool Enabled() { return (ReadContrast().flags & 1)!=0; }
    public static void Contrast(bool enabled) {
        HC data = ReadContrast();
        data.flags = enabled ? (data.flags | 1u) : (data.flags & ~1u);
        data.scheme = IntPtr.Zero;
        if (!SystemParametersInfo(0x43,data.size,ref data,3))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    }
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool AllowSetForegroundWindow(uint child);
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out Point p);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string name, string title);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint msg, IntPtr wp, IntPtr lp);
    public static IntPtr OwnedWindow(string name, int pid) {
        var w = FindWindow(name, null);
        uint owner;
        return w != IntPtr.Zero && GetWindowThreadProcessId(w, out owner) != 0 && owner == pid ? w : IntPtr.Zero;
    }
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint x, uint y, uint data, UIntPtr info);
}
'@
function Enter-TestWindow {
    $form = [System.Windows.Forms.Form]::new()
    $form.StartPosition = 'Manual'
    $form.FormBorderStyle = 'None'
    $form.ShowInTaskbar = $false
    $form.AutoScaleMode = [System.Windows.Forms.AutoScaleMode]::None
    $form.TopMost = $true
    $form.Text = 'WSnip test launcher'
    $form.SetBounds(72, 72, 96, 56)
    $form.Show()
    $form.Activate()
    $p = [TestInput+Point]::new()
    # The first show can perform another layout at 144 DPI. Always calculate
    # the actual client center and confirm the target immediately before input.
    $hits = 0
    for ($attempt = 0; $attempt -lt 100; $attempt++) {
        [System.Windows.Forms.Application]::DoEvents()
        if ($attempt % 10 -eq 0) { $form.BringToFront(); $form.Activate() }
        $center = $form.PointToScreen([System.Drawing.Point]::new([int]($form.ClientSize.Width / 2), [int]($form.ClientSize.Height / 2)))
        if (![TestInput]::SetCursorPos($center.X, $center.Y)) { throw 'Cannot position the guest pointer' }
        if ([TestInput]::GetCursorPos([ref]$p) -and [TestInput]::WindowFromPoint($p) -eq $form.Handle) {
            $hits++
            if ([TestInput]::GetForegroundWindow() -eq $form.Handle) {
                if ($attempt -gt 0) { Write-Report "Acquired launcher after $attempt retries, verified hits=$hits" }
                return $form
            }
            # Only click the test launcher's own verified client area.
            [TestInput]::mouse_event(6, 0, 0, 0, [UIntPtr]::Zero)
        }
        Start-Sleep -Milliseconds 60
    }
    Write-Report "Launcher failed, hits=$hits visible=$($form.Visible) bounds=$($form.Bounds) pointer=$($p.X),$($p.Y) dpi=$([TestInput]::GetDpiForWindow($form.Handle))"
    $form.Dispose()
    throw 'The test launcher did not acquire the foreground'
}


# Only the disposable guest has a virtual hardware keyboard. The portable
# test has just created this guest account's local PreferencesV1 record.
function Test-ModifierShortcut {
    $reg = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\WSnip', $true)
    if (!$reg) { throw 'Missing guest preferences' }
    $prior = $null
    $app = $null
    $form = $null
    try {
        $prior = $reg.GetValue('PreferencesV1')
        if (!($prior -is [byte[]])) { throw 'Missing portable test profile' }
        $json = [Text.Encoding]::UTF8.GetString($prior)
        $hotkey = [regex]::new('("hotkeys"\s*:\s*\[\s*)[0-9]+')
        if (!$hotkey.IsMatch($json)) { throw 'Cannot set the region shortcut' }
        # MOD_CONTROL | double-tap flag, modifier-only sentinel.
        $changed = $hotkey.Replace($json, ('${1}' + [string]0x4002ffff), 1)
        $reg.SetValue('PreferencesV1', [Text.Encoding]::UTF8.GetBytes($changed), [Microsoft.Win32.RegistryValueKind]::Binary)
        $app = Start-Process -FilePath (Resolve-Path '.\WSnip.exe').Path -ArgumentList '--tray' -PassThru
        $deadline = [DateTime]::UtcNow.AddSeconds(12)
        while ([TestInput]::OwnedWindow('WSnip.TrayHost', $app.Id) -eq [IntPtr]::Zero) {
            if ($app.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'No tray' }
            Start-Sleep -Milliseconds 40
        }
        $form = Enter-TestWindow
        $form.KeyPreview = $true
        $form.Tag = [int[]]@(0,0)
        $form.add_KeyDown({ if ($_.KeyCode -eq 'ControlKey') { $this.Tag[0]++ } })
        $form.add_KeyUp({ if ($_.KeyCode -eq 'ControlKey') { $this.Tag[1]++ } })
        Write-Report 'WSNIP_TEST_CTRL_PAIR'
        $deadline = [DateTime]::UtcNow.AddSeconds(18)
        do {
            [System.Windows.Forms.Application]::DoEvents()
            $capture = [TestInput]::OwnedWindow('WSnip.Selection', $app.Id)
            if ($capture -ne [IntPtr]::Zero -and [TestInput]::IsWindowVisible($capture)) { break }
            Start-Sleep -Milliseconds 10
        } while ([DateTime]::UtcNow -lt $deadline)
        Write-Report "Guest modifier events down=$($form.Tag[0]) up=$($form.Tag[1])"
        if ($capture -eq [IntPtr]::Zero -or ![TestInput]::IsWindowVisible($capture)) { throw 'Double tap did not open capture' }
        if ($form.Tag[0] -ne 2 -or $form.Tag[1] -ne 2) { throw 'Modifier input did not pass through' }
        [void][TestInput]::PostMessage($capture, 0x10, [IntPtr]::Zero, [IntPtr]::Zero)
    } finally {
        if ($form) { $form.Dispose() }
        if ($app -and !$app.HasExited) {
            $tray = [TestInput]::OwnedWindow('WSnip.TrayHost', $app.Id)
            if ($tray -ne [IntPtr]::Zero) { [void][TestInput]::PostMessage($tray, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) }
            if (!$app.WaitForExit(4000)) { $app.Kill(); $app.WaitForExit() }
        }
        if ($prior -is [byte[]]) { $reg.SetValue('PreferencesV1', $prior, [Microsoft.Win32.RegistryValueKind]::Binary) }
        $reg.Dispose()
    }
}

function Invoke-GuestProcess([string] $exe, [string[]] $arguments, [int] $timeoutMs = 120000) {
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $exe
    $startInfo.WorkingDirectory = (Get-Location).Path
    $startInfo.Arguments = (($arguments | ForEach-Object {
        # Windows CRT parsing doubles backslashes before a quote and at the argument boundary.
        '"' + (($_ -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1') + '"'
    }) -join ' ')
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    # Process.Start owns the original handle, including for children that exit immediately.
    $window = Enter-TestWindow
    try {
        $process = [System.Diagnostics.Process]::Start($startInfo)
        # A GUI child may not yet have initialized its message queue.
        # Do not force activation if focus has already moved to the child.
        $window.TopMost = $false
        for ($i = 0; $i -lt 25; $i++) {
            [System.Windows.Forms.Application]::DoEvents()
            if ($process.HasExited -or [TestInput]::GetForegroundWindow() -ne $window.Handle) { break }
            if ([TestInput]::AllowSetForegroundWindow($process.Id)) { break }
            Start-Sleep -Milliseconds 10
        }
        Write-Report "Launched from the foreground, handoff checks=$i"
    } finally {
        $window.Dispose()
        [System.Windows.Forms.Application]::DoEvents()
    }
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (!$process.HasExited -and $clock.ElapsedMilliseconds -lt $timeoutMs) {
            $wait = [Math]::Min(10000, [int]($timeoutMs - $clock.ElapsedMilliseconds))
            if ($wait -le 0 -or $process.WaitForExit($wait)) { break }
            Write-Report "Still running $([IO.Path]::GetFileName($exe)) elapsedMs=$($clock.ElapsedMilliseconds) uptimeMs=$([Environment]::TickCount) utcSec=$([DateTimeOffset]::UtcNow.ToUnixTimeSeconds())"
        }
        if (!$process.HasExited) {
            if (!$process.HasExited) { $process.Kill() }
            $process.WaitForExit()
            $exitCode = 124
        } else {
            $exitCode = $process.ExitCode
        }
        foreach ($stream in @($stdout, $stderr)) {
            if ($stream.Wait(2000)) {
                $stream.Result -split '\r?\n' | Where-Object { $_ } | ForEach-Object { Write-Report $_ }
            } else {
                Write-Report 'A child process kept the output pipe open after exit.'
            }
        }
        return $exitCode
    } finally {
        $process.Dispose()
    }
}

try {
    $os = Get-CimInstance Win32_OperatingSystem
    $arch = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture
    $session = (Get-Process -Id $PID).SessionId
    Write-Report "Virtual CPU count=$([Environment]::ProcessorCount), visible memory KiB=$($os.TotalVisibleMemorySize)"
    Write-Report "Windows client=$($os.Caption) build=$($os.BuildNumber) arch=$arch product=$($os.ProductType) session=$session"
    if ($arch -ne 'X64' -or $os.ProductType -ne 1 -or [int] $os.BuildNumber -lt 22000 -or $session -le 0) {
        throw 'Expected native x64 processes in a Windows 11 client desktop session'
    }
    $context = [TestInput]::SetThreadDpiAwarenessContext([IntPtr](-4))
    if ($context -eq [IntPtr]::Zero) { throw 'Cannot measure the active desktop DPI' }
    $deadline = [DateTime]::UtcNow.AddMinutes(2)
    while (!(Get-Process explorer -ErrorAction SilentlyContinue | Where-Object SessionId -eq $session)) {
        if ([DateTime]::UtcNow -gt $deadline) { throw 'No Explorer in the interactive session' }
        Start-Sleep -Milliseconds 500
    }
    Get-CimInstance Win32_VideoController | ForEach-Object {
        Write-Report "Display adapter=$($_.Name) driver=$($_.DriverVersion) mode=$($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)"
    }
    if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'boot-baseline')) {
        Write-Report 'Begin WSnipClientBootBaseline'
        Write-Report "Default desktop ready at $([Environment]::TickCount) ms"
        while ([Environment]::TickCount -lt 300000) {
            Start-Sleep -Seconds 10
            Write-Report "Baseline uptimeMs=$([Environment]::TickCount)"
        }
        Write-Report "Boot baseline passed at $([Environment]::TickCount) ms without running WSnip"
        Write-Report 'Exit WSnipClientBootBaseline 0'
    }
    $probe = [System.Windows.Forms.Form]::new()
    try {
        $measured = [TestInput]::GetDpiForWindow($probe.Handle)
        Write-Report "Desktop physical=$([TestInput]::GetSystemMetrics(0))x$([TestInput]::GetSystemMetrics(1)) windowDpi=$measured"
    } finally { $probe.Dispose() }
    if ($measured -ne $targetDpi) { Write-Report "DPI mismatch, requested $targetDpi measured $measured" }
    $work = 'C:\wsnip-client'
    New-Item -ItemType Directory $work -Force | Out-Null
    Copy-Item -Path "$PSScriptRoot\*" -Destination $work -Force
    Set-Location $work
    $env:WSNIP_DESKTOP_TESTS = '1'
    if (Test-Path -LiteralPath 'repeat-portable') {
        if ($measured -ne 192 -or $targetDpi -ne 192) { throw 'Expected a 200 percent portable replay' }
        $launcher = (Resolve-Path -LiteralPath 'WSnipCleanDesktop.exe').Path
        $launchArgs = @("$work\WSnipPortableDesktopTests.exe", "$work\WSnip.exe", '--chart-replay')
        $runs = [ordered]@{}
        foreach ($round in 1..4) {
            $launchArgs[2] = "--chart-replay$round"
            $caseName = "WSnipPortableReplay$round"
            Write-Report "Begin $caseName"
            $runs[$caseName] = Invoke-GuestProcess $launcher $launchArgs 240000
            if (!(Test-Path -LiteralPath 'foreground-tests.log')) { throw 'Expected a fresh replay log' }
            Get-Content -LiteralPath 'foreground-tests.log' | ForEach-Object { Write-Report $_ }
            Move-Item -LiteralPath 'foreground-tests.log' -Destination "portable-$round.log"
            Write-Report "Exit $caseName $($runs[$caseName])"
        }
        if ($runs.Count -ne 4 -or ($runs.Values -ne 0)) { throw 'A portable replay failed or skipped' }
        Write-Report 'WSNIP_CLIENT_RESULT=0'
        return
    }
    # Windows PowerShell 5.1 emits a JSON array as one pipeline object.
    $cases = ConvertFrom-Json -InputObject (Get-Content -LiteralPath 'cases.json' -Raw)
    if (!$cases) { throw 'No tests in payload' }
    Write-Report 'Running in the default desktop of the isolated offline guest.'
    $results = [ordered]@{}
    # This case makes a lossless text-only clipboard snapshot. Run it
    # before any image or OLE fixture has populated this fresh guest.
    $early = @('WSnipSelectionCopyTests', 'WSnipCaptureStartupDesktopTests', 'WSnipControlProbeDesktopTests',
               'WSnipCollageViewerDesktopTests', 'WSnipStickyDirectoryDesktopTests', 'WSnipPinViewDesktopTests',
               'WSnipOcrReviewTests', 'WSnipRecordingAreaDesktopTests', 'WSnipTextFormatDesktopTests')
    $ordered = @(foreach ($name in $early) { $cases | Where-Object name -eq $name })
    $ordered += @($cases | Where-Object { $early -notcontains $_.name })
    if ($ordered.Count -ne $cases.Count) { throw 'Incomplete test list' }
    if ($cases.Count -lt 43) { throw 'Incomplete foreground test list' }
    $index = 0
    foreach ($name in @('WSnipLateSideDesktopTests', 'WSnipColumnEndsDesktopTests',
                        'WSnipWheelTakeoverDesktopTests', 'WSnipWheelDirectionDesktopTests',
                        'WSnipColumnEndsDesktopTests', 'WSnipLateSideDesktopTests', 'WSnipWholeEdgeDesktopTests',
                        'WSnipShortRepaintDesktopTests', 'WSnipPageEndsDesktopTests',
                        'WSnipWheelTakeoverDesktopTests', 'WSnipWheelDirectionDesktopTests',
                        'WSnipIdleRefreshDesktopTests', 'WSnipFoldbackDirectoryDesktopTests',
                        'WSnipClipboardTests', 'WSnipStoppingSidebarDesktopTests', 'WSnipClipboardTests',
                        'WSnipMultipleGapsDesktopTests')) {
        $template = @($cases | Where-Object name -eq $name)
        if ($template.Count -ne 1) { throw "Missing desktop case $name" }
        $again = $template[0].PSObject.Copy()
        $index += 1
        $again.name = "Repeat${index}_$name"
        $ordered += $again
    }
    $ordered += [PSCustomObject]@{ name = 'WSnipPortableDesktopTests'; exe = 'WSnipCleanDesktop.exe'
        args = @("$work\WSnipPortableDesktopTests.exe", "$work\WSnip.exe"); timeout = 90 }
    Write-Report "Desktop test count=$($ordered.Count)"
    $exports = 'WSnipScrollExportTests.exe'
    $ordered += [PSCustomObject]@{ name = 'LargeScrollExport'; exe = $exports; args = @() }
    foreach ($direction in @('down','across')) {
        $ordered += [PSCustomObject]@{ name = "Held_$direction"; exe = $exports; args = @('--benchmark', $direction, '--snapshot') }
        $ordered += [PSCustomObject]@{ name = "Export_$direction"; exe = $exports; args = @('--benchmark', $direction) }
    }
    $encoder = 'WSnipImageExportTests.exe'
    $ordered += [PSCustomObject]@{ name = 'ImageExport'; exe = $encoder; args = @() }
    foreach ($kind in @('opaque','alpha')) {
        foreach ($mode in @('bitmap','direct')) {
            $ordered += [PSCustomObject]@{ name = "PNG_${kind}_$mode"; exe = $encoder; args = @('--benchmark', $kind, $mode) }
        }
    }
    foreach ($test in $ordered) {
        if ($test.name -isnot [string] -or $test.exe -isnot [string] -or $results.Contains($test.name)) {
            throw 'Invalid test entry in cases.json'
        }
        $exe = (Resolve-Path -LiteralPath $test.exe).Path
        $arguments = @($test.args | Where-Object { $_ -ne $null })
        $dwm = (Get-Process -Name dwm -ErrorAction SilentlyContinue | Where-Object SessionId -eq $session | Select-Object -First 1)
        Write-Report "Time uptimeMs=$([Environment]::TickCount) dwmCpuMs=$([int]($dwm.CPU * 1000))"
        Write-Report "Begin $($test.name)"
        $limit = if ($test.timeout) { 1000 * [int]$test.timeout } else { 120000 }
        $results[$test.name] = Invoke-GuestProcess $exe $arguments $limit
        if ($test.name -eq 'WSnipPortableDesktopTests' -and (Test-Path -LiteralPath 'foreground-tests.log')) {
            Get-Content -LiteralPath 'foreground-tests.log' | ForEach-Object { Write-Report $_ }
        }
        Write-Report "Exit $($test.name) $($results[$test.name])"
    }
    if ($results.Count -ne $ordered.Count) { throw 'Incomplete desktop or export results' }
    $expected = $ordered.Count
    Write-Report 'Begin WSnipModifierShortcutTests'
    try {
        Test-ModifierShortcut
        $results['WSnipModifierShortcutTests'] = 0
    } catch {
        Write-Report "Modifier test failed at line $($_.InvocationInfo.ScriptLineNumber), code=$($_.Exception.HResult)"
        $results['WSnipModifierShortcutTests'] = 1
    }
    Write-Report "Exit WSnipModifierShortcutTests $($results['WSnipModifierShortcutTests'])"
    $expected++
    $palette = ConvertFrom-Json -InputObject (Get-Content -LiteralPath 'contrast.json' -Raw)
    if ($palette.Count -ne 13) { throw 'Incomplete appearance list' }
    function Invoke-Appearance([string] $prefix, [bool] $contrast) {
        foreach ($test in $palette) {
            $caseName = "$prefix`_$($test.name)"
            if ($results.Contains($caseName)) { throw 'Duplicate appearance test' }
            $exe = (Resolve-Path -LiteralPath $test.exe).Path
            $arguments = @($test.args | Where-Object { $_ -ne $null })
            $limit = if ($test.timeout) { 1000 * [int]$test.timeout } else { 120000 }
            Write-Report "Begin $caseName"
            $results[$caseName] = Invoke-GuestProcess $exe $arguments $limit
            Write-Report "Exit $caseName $($results[$caseName])"
            if ([TestInput]::Enabled() -ne $contrast) { throw 'Unexpected contrast state during the test' }
        }
    }
    $personalize = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize'
    if (!(Test-Path -LiteralPath $personalize)) { $null = New-Item -Path $personalize -Force }
    $old = Get-ItemPropertyValue -LiteralPath $personalize -Name AppsUseLightTheme -ErrorAction SilentlyContinue
    try {
        $null = New-ItemProperty -LiteralPath $personalize -Name AppsUseLightTheme -Value 0 -PropertyType DWord -Force
        if ((Get-ItemPropertyValue -LiteralPath $personalize -Name AppsUseLightTheme) -ne 0) {
            throw 'Could not enable the dark application palette'
        }
        Write-Report 'Dark application palette enabled'
        Invoke-Appearance 'Dark' $false
    } finally {
        if ($null -eq $old) { Remove-ItemProperty -LiteralPath $personalize -Name AppsUseLightTheme }
        else { Set-ItemProperty -LiteralPath $personalize -Name AppsUseLightTheme -Value $old }
    }
    $expected += $palette.Count
    $restore = [TestInput]::Enabled()
    function Write-Colors([string] $stage) {
        Write-Report "$stage contrast=$([TestInput]::Enabled()) window=$([TestInput]::GetSysColor(5)) text=$([TestInput]::GetSysColor(8)) highlight=$([TestInput]::GetSysColor(13)) onHighlight=$([TestInput]::GetSysColor(14))"
    }
    Write-Colors 'Default'
    try {
        [TestInput]::Contrast($true)
        Start-Sleep -Seconds 3
        Write-Colors 'Test'
        if (![TestInput]::Enabled()) { throw 'Windows did not enable high contrast' }
        Invoke-Appearance 'Contrast' $true
    } finally {
        [TestInput]::Contrast($restore)
        Start-Sleep -Seconds 2
        Write-Colors 'Restored'
        if ([TestInput]::Enabled() -ne $restore) { throw 'Failed to restore guest accessibility state' }
    }
    $expected += $palette.Count
    Write-Report "Results received=$($results.Count) expected=$expected"
    if ($results.Count -ne $expected) { throw 'Incomplete desktop and contrast test run' }
    Write-Report (ConvertTo-Json $results -Compress)
    if ($measured -ne $targetDpi) { throw "Expected $targetDpi DPI, measured $measured" }
    if ($results.Values -ne 0) { throw 'A Windows 11 x64 desktop test failed or skipped' }
    Write-Report 'WSNIP_CLIENT_RESULT=0'
} catch {
    Write-Report "Guest check failed at line $($_.InvocationInfo.ScriptLineNumber), code=$($_.Exception.HResult)"
    Write-Report 'WSNIP_CLIENT_RESULT=1'
} finally {
    $serial.Dispose()
}
