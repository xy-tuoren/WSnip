param([switch] $Isolated)
$ErrorActionPreference = 'Stop'
$work = 'C:\wsnip-client'
$report = Join-Path $work 'input-log.txt'
$sessionResult = Join-Path $work 'input-result.json'
$reported = 0
if (!$Isolated) {
    $serial = [System.IO.Ports.SerialPort]::new('COM1', 115200)
    $serial.Open()
}
function Write-Report([string] $line) {
    if ($Isolated) {
        [IO.File]::AppendAllText($report, $line + [Environment]::NewLine, [Text.Encoding]::UTF8)
    } else {
        $serial.WriteLine($line)
    }
}
function Publish-Reports {
    if (!(Test-Path -LiteralPath $report)) { return }
    $lines = @(Get-Content -LiteralPath $report -Encoding UTF8)
    while ($script:reported -lt $lines.Count) {
        Write-Report $lines[$script:reported]
        $script:reported++
    }
}

function Invoke-GuestProcess([string] $exe, [string[]] $arguments, [int] $timeoutMs = 120000, [switch] $Monitor) {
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
    $process = [System.Diagnostics.Process]::Start($startInfo)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (!$process.WaitForExit(5000) -and $clock.ElapsedMilliseconds -lt $timeoutMs) {
            if ($Monitor) { Publish-Reports; continue }
            Write-Report "Still running $([IO.Path]::GetFileName($exe)) elapsedMs=$($clock.ElapsedMilliseconds) uptimeMs=$([Environment]::TickCount)"
        }
        if ($Monitor) { Publish-Reports }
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
    if (!$Isolated) {
        $os = Get-CimInstance Win32_OperatingSystem
        $arch = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture
        $session = (Get-Process -Id $PID).SessionId
        Write-Report "Windows client=$($os.Caption) build=$($os.BuildNumber) arch=$arch product=$($os.ProductType) session=$session"
        if ($arch -ne 'X64' -or $os.ProductType -ne 1 -or [int] $os.BuildNumber -lt 22000 -or $session -le 0) {
            throw 'Expected native x64 processes in a Windows 11 client desktop session'
        }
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
        New-Item -ItemType Directory $work -Force | Out-Null
        Copy-Item -Path "$PSScriptRoot\*" -Destination $work -Force
    }
    Set-Location $work
    $env:WSNIP_DESKTOP_TESTS = '1'
    # Windows PowerShell 5.1 emits a JSON array as one pipeline object.
    $cases = ConvertFrom-Json -InputObject (Get-Content -LiteralPath 'cases.json' -Raw)
    if (!$cases) { throw 'No tests in payload' }
    $compositor = @('WSnipHdrDesktopTests', 'WSnipWindowCaptureTests', 'WSnipRegionWithoutPointerTests')
    $results = [ordered]@{}
    if (!$Isolated) {
        # Keep the same clean input desktop across the focus and wheel cases.
        # Only the compositor checks run after returning to the shell desktop.
        $launcher = (Resolve-Path -LiteralPath 'WSnipCleanDesktop.exe').Path
        $child = (Resolve-Path -LiteralPath 'run-guest.ps1').Path
        $argsForLauncher = @('--test-desktop', "$PSHOME\powershell.exe", '-NoProfile', '-NonInteractive', '-File', $child, '-Isolated')
        Write-Report 'Begin isolated input tests'
        $code = Invoke-GuestProcess $launcher $argsForLauncher 1090000 -Monitor
        if ($code -ne 0 -or !(Test-Path -LiteralPath $sessionResult)) {
            if (Test-Path -LiteralPath 'foreground-tests.log') {
                Get-Content 'foreground-tests.log' | Select-Object -Last 12 | ForEach-Object { Write-Report $_ }
            }
            throw "Clean input desktop runner exited with code $code"
        }
        $observed = ConvertFrom-Json -InputObject (Get-Content $sessionResult -Encoding UTF8 -Raw)
        foreach ($entry in $observed.PSObject.Properties) { $results[$entry.Name] = [int] $entry.Value }
        Write-Report 'Restored the default desktop for compositor tests'
        Start-Sleep -Milliseconds 2000
    }
    foreach ($test in $cases) {
        if (($test.name -in $compositor) -eq [bool] $Isolated) { continue }
        if ($test.name -isnot [string] -or $test.exe -isnot [string] -or $results.Contains($test.name)) {
            throw 'Invalid test entry in cases.json'
        }
        $exe = (Resolve-Path -LiteralPath $test.exe).Path
        $arguments = @($test.args | Where-Object { $_ -ne $null })
        Write-Report "Time uptimeMs=$([Environment]::TickCount)"
        Write-Report "Begin $($test.name)"
        $results[$test.name] = Invoke-GuestProcess $exe $arguments
        Write-Report "Exit $($test.name) $($results[$test.name])"
    }
    if ($Isolated) {
        ConvertTo-Json $results -Compress | Set-Content $sessionResult -Encoding UTF8
        exit 0
    }
    if ($results.Count -ne $cases.Count) { throw 'Incomplete output from isolated input tests' }
    Write-Report (ConvertTo-Json $results -Compress)
    if ($results.Values -ne 0) { throw 'A Windows 11 x64 desktop test failed or skipped' }
    Write-Report 'WSNIP_CLIENT_RESULT=0'
} catch {
    Write-Report $_.ToString()
    Write-Report $_.ScriptStackTrace
    if ($Isolated) { exit 1 }
    Write-Report 'WSNIP_CLIENT_RESULT=1'
} finally {
    if (!$Isolated) { $serial.Dispose() }
}
