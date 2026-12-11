$ErrorActionPreference = 'Stop'
$serial = [System.IO.Ports.SerialPort]::new('COM1', 115200)
$serial.Open()
function Write-Report([string] $line) { $serial.WriteLine($line) }
try {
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
    $work = 'C:\wsnip-client'
    New-Item -ItemType Directory $work -Force | Out-Null
    Copy-Item -Path "$PSScriptRoot\*" -Destination $work -Force
    Set-Location $work
    $env:WSNIP_DESKTOP_TESTS = '1'
    $env:RUNNER_ENVIRONMENT = 'github-hosted'
    $cases = @(Get-Content cases.json -Raw | ConvertFrom-Json)
    if ($cases.Count -eq 0) { throw 'No tests in payload' }
    $results = [ordered]@{}
    foreach ($test in $cases) {
        Remove-Item foreground-tests.log, stdout.log, stderr.log -ErrorAction SilentlyContinue
        $direct = $test.name -eq 'WSnipWindowCaptureTests'
        $exe = (Resolve-Path -LiteralPath $test.exe).Path
        $runner = if ($direct) { $exe } else { (Resolve-Path 'WSnipCleanDesktop.exe').Path }
        $arguments = if ($direct) { @($test.args) } else { @($exe) + @($test.args) }
        $options = @{ FilePath = $runner; PassThru = $true; RedirectStandardOutput = 'stdout.log'; RedirectStandardError = 'stderr.log'; WindowStyle = 'Hidden' }
        if ($arguments.Count -gt 0) { $options.ArgumentList = $arguments }
        Write-Report "Begin $($test.name)"
        $process = Start-Process @options
        if (!$process.WaitForExit(120000)) {
            $process.Kill()
            $process.WaitForExit()
            $results[$test.name] = 124
        } else {
            $results[$test.name] = $process.ExitCode
        }
        foreach ($log in @('stdout.log', 'stderr.log', 'foreground-tests.log')) {
            if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log | ForEach-Object { Write-Report $_ } }
        }
        Write-Report "Exit $($test.name) $($results[$test.name])"
    }
    Write-Report (ConvertTo-Json $results -Compress)
    if ($results.Values -ne 0) { throw 'A Windows 11 x64 desktop test failed or skipped' }
    Write-Report 'WSNIP_CLIENT_RESULT=0'
} catch {
    Write-Report $_.ToString()
    Write-Report 'WSNIP_CLIENT_RESULT=1'
} finally {
    $serial.Dispose()
}
