# Install the two pinned OPUS-MT model packs into this component's folder.
param([string]$ArchiveFolder = '')

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$packs = @(
    @{ Pair = 'en-zh'; Archive = 'translate-en_zh-1_9'; Hash = '433e7c4f034d87fbe2353161e05f18646d7999452f801a4e1f0378522b9850ab' },
    @{ Pair = 'zh-en'; Archive = 'translate-zh_en-1_9'; Hash = '62e7af5a3a48b530e47b7b3e5c78c2de79073ecd815750d2bf3ab35b4a67da2d' }
)
$files = @('README.md', 'sentencepiece.model', 'model/config.json', 'model/shared_vocabulary.json', 'model/model.bin')
$modelDir = Join-Path $PSScriptRoot 'models'
$workDir = Join-Path $PSScriptRoot ('.install-' + [Guid]::NewGuid().ToString('N'))
$nextDir = Join-Path $workDir 'next'
$backupDir = Join-Path $workDir 'previous'
$keepBackup = $false
[void][IO.Directory]::CreateDirectory($nextDir)
try {
    foreach ($pack in $packs) {
        $url = "https://argos-net.com/v1/$($pack.Archive).argosmodel"
        if ($ArchiveFolder) {
            $zipFile = Join-Path $ArchiveFolder "$($pack.Archive).argosmodel"
        } else {
            $zipFile = Join-Path $workDir 'pack.zip'
            Write-Host "Downloading $($pack.Pair)"
            Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $zipFile -TimeoutSec 120
        }
        if ((Get-FileHash -LiteralPath $zipFile -Algorithm SHA256).Hash -ne $pack.Hash) {
            throw "The $($pack.Pair) archive failed SHA-256 verification."
        }
        $zip = [IO.Compression.ZipFile]::OpenRead($zipFile)
        try {
            foreach ($name in $files) {
                $entry = $zip.GetEntry("$($pack.Archive)/$name")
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
    if ([IO.Directory]::Exists($modelDir)) { [IO.Directory]::Move($modelDir, $backupDir) }
    try {
        [IO.Directory]::Move($nextDir, $modelDir)
    } catch {
        if ([IO.Directory]::Exists($backupDir)) {
            $keepBackup = $true
            [IO.Directory]::Move($backupDir, $modelDir)
            $keepBackup = $false
        }
        throw
    }
    Write-Host 'English and Simplified Chinese models installed.'
} finally {
    if ($keepBackup) {
        Write-Warning "The previous models are saved at $backupDir."
    } else {
        Remove-Item -LiteralPath $workDir -Recurse -Force
    }
}
