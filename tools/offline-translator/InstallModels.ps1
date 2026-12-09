# Install pinned Argos model packs into this component's folder.
param(
    [string]$ArchiveFolder = '',
    [ValidateSet('Chinese', 'Japanese', 'Korean', 'All')][string]$Language = 'Chinese'
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$catalog = @(
    @{ Language = 'Chinese'; Pair = 'en-zh'; Archive = 'translate-en_zh-1_9'; Root = 'translate-en_zh-1_9'; Hash = '433e7c4f034d87fbe2353161e05f18646d7999452f801a4e1f0378522b9850ab' },
    @{ Language = 'Chinese'; Pair = 'zh-en'; Archive = 'translate-zh_en-1_9'; Root = 'translate-zh_en-1_9'; Hash = '62e7af5a3a48b530e47b7b3e5c78c2de79073ecd815750d2bf3ab35b4a67da2d' },
    @{ Language = 'Japanese'; Pair = 'en-ja'; Archive = 'translate-en_ja-1_1'; Root = 'en_ja'; Hash = '16300cc4eaa85320520cabcf433b63d01be40ef6966251de72043a083408f716' },
    @{ Language = 'Japanese'; Pair = 'ja-en'; Archive = 'translate-ja_en-1_1'; Root = 'ja_en'; Hash = '623e3477959a815eb0a5ef53e09079ae8f1f9d3bbcd230473baf28c03fb83335' },
    @{ Language = 'Korean'; Pair = 'en-ko'; Archive = 'translate-en_ko-1_1'; Root = 'en_ko'; Hash = 'e03d8e65e6d44525ec5808c3409fcf8728c76c2c76925372b6d3dc3278de17fc' },
    @{ Language = 'Korean'; Pair = 'ko-en'; Archive = 'translate-ko_en-1_1'; Root = 'ko_en'; Hash = '6da8f3db6ca40f42b1875570a1c06856f6e17c7ef62845d85de217ba548c1471' }
)
$packs = @($catalog | Where-Object { $Language -eq 'All' -or $_.Language -eq $Language })
$modelDir = Join-Path $PSScriptRoot 'models'
$workDir = Join-Path $PSScriptRoot ('.install-' + [Guid]::NewGuid().ToString('N'))
$nextDir = Join-Path $workDir 'next'
$backupDir = Join-Path $workDir 'previous'
$keepBackup = $false
$modelLock = $null
[void][IO.Directory]::CreateDirectory($nextDir)
try {
    foreach ($pack in $packs) {
        if ($ArchiveFolder) {
            $zipFile = Join-Path $ArchiveFolder "$($pack.Archive).argosmodel"
        } else {
            $zipFile = Join-Path $workDir 'pack.zip'
            Write-Host "Downloading $($pack.Pair)"
            Invoke-WebRequest -UseBasicParsing -Uri "https://argos-net.com/v1/$($pack.Archive).argosmodel" -OutFile $zipFile -TimeoutSec 180
        }
        if ((Get-FileHash -LiteralPath $zipFile -Algorithm SHA256).Hash -ne $pack.Hash) {
            throw "The $($pack.Pair) archive failed SHA-256 verification."
        }
        $names = @('README.md', 'sentencepiece.model', 'model/model.bin')
        if ($pack.Language -eq 'Chinese') { $names += @('model/config.json', 'model/shared_vocabulary.json') }
        else { $names += 'model/shared_vocabulary.txt' }
        $zip = [IO.Compression.ZipFile]::OpenRead($zipFile)
        try {
            foreach ($name in $names) {
                $entry = $zip.GetEntry("$($pack.Root)/$name")
                if (-not $entry) { throw "The $($pack.Pair) archive is missing $name." }
                $destination = Join-Path (Join-Path $nextDir $pack.Pair) $name
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $destination, $false)
            }
        } finally {
            $zip.Dispose()
        }
        if (-not $ArchiveFolder) { Remove-Item -LiteralPath $zipFile }
    }

    [void][IO.Directory]::CreateDirectory($modelDir)
    [void][IO.Directory]::CreateDirectory($backupDir)
    $modelLock = [IO.FileStream]::new((Join-Path $modelDir '.install.lock'), [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 4096, [IO.FileOptions]::DeleteOnClose)
    $installed = @()
    try {
        foreach ($pack in $packs) {
            $target = Join-Path $modelDir $pack.Pair
            if ([IO.Directory]::Exists($target)) { [IO.Directory]::Move($target, (Join-Path $backupDir $pack.Pair)) }
            [IO.Directory]::Move((Join-Path $nextDir $pack.Pair), $target)
            $installed += $pack.Pair
        }
    } catch {
        $keepBackup = $true
        foreach ($pack in $packs) {
            $target = Join-Path $modelDir $pack.Pair
            $previous = Join-Path $backupDir $pack.Pair
            if ($installed -contains $pack.Pair) { [IO.Directory]::Move($target, (Join-Path $nextDir $pack.Pair)) }
            if ([IO.Directory]::Exists($previous)) { [IO.Directory]::Move($previous, $target) }
        }
        $keepBackup = $false
        throw
    }
    Write-Host ("Installed models: " + ($installed -join ', '))
} finally {
    if ($modelLock) { $modelLock.Dispose() }
    if ($keepBackup) {
        Write-Warning "The previous models are saved at $backupDir."
    } else {
        Remove-Item -LiteralPath $workDir -Recurse -Force
    }
}
