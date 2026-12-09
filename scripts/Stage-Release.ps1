[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory)][string]$X64Executable,
    [Parameter(Mandatory)][string]$Arm64Executable,
    [string]$Destination = 'dist-release'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$source = Get-Content (Join-Path $repo 'CMakeLists.txt') -Raw
$project = [regex]::Match($source, '(?m)^project\(WSnip VERSION ([0-9]+\.[0-9]+\.[0-9]+) LANGUAGES CXX\)$')
if (!$project.Success -or $Tag -cne ('v' + $project.Groups[1].Value)) {
    throw 'The tag must exactly match the WSnip project version.'
}
$version = $project.Groups[1].Value

function Get-ReleaseSigner([string]$Path, [int]$Machine) {
    $file = Get-Item -LiteralPath $Path
    if ($file.PSIsContainer -or $file.Length -lt 64 -or $file.Length -gt 32MB) {
        throw 'Expected an executable under 32 MiB.'
    }
    $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($file.FullName))
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw 'The file is missing the DOS header.' }
        $reader.BaseStream.Position = 60
        $offset = $reader.ReadInt32()
        if ($offset -lt 64 -or $offset -gt ($file.Length - 6)) { throw 'Invalid PE header offset.' }
        $reader.BaseStream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne $Machine) {
            throw 'The executable architecture does not match its release asset name.'
        }
    } finally {
        $reader.Dispose()
    }
    if ($file.VersionInfo.OriginalFilename -cne 'WSnip.exe' -or $file.VersionInfo.ProductVersion -cne $version -or
        $file.VersionInfo.FileVersion -cne $version) {
        throw 'The application identity or version resource does not match the release tag.'
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $file.FullName
    if ($signature.Status -ne 'Valid' -or !$signature.SignerCertificate -or !$signature.TimeStamperCertificate) {
        throw 'Each executable must have a trusted, timestamped Authenticode signature.'
    }
    $signature.SignerCertificate.GetPublicKeyString()
}

$x64Key = Get-ReleaseSigner $X64Executable 0x8664
$arm64Key = Get-ReleaseSigner $Arm64Executable 0xaa64
if ($x64Key -cne $arm64Key) { throw 'Sign both builds with the same publishing key.' }
if (Test-Path -LiteralPath $Destination) { throw 'Choose a new release output directory.' }
$output = (New-Item -ItemType Directory -Path $Destination).FullName
$files = @()
foreach ($build in @(@{ Arch = 'x64'; Path = $X64Executable }, @{ Arch = 'ARM64'; Path = $Arm64Executable })) {
    $name = 'WSnip-windows-' + $build.Arch
    $signed = Join-Path $output ($name + '.exe')
    $zip = Join-Path $output ($name + '.zip')
    $portable = (New-Item -ItemType Directory -Path (Join-Path $output $name)).FullName
    try {
        Copy-Item -LiteralPath $build.Path -Destination $signed
        Copy-Item -LiteralPath $signed -Destination (Join-Path $portable 'WSnip.exe')
        Copy-Item -LiteralPath (Join-Path $repo 'LICENSE'), (Join-Path $repo 'licenses') -Recurse -Destination $portable
        Compress-Archive -Path (Join-Path $portable '*') -DestinationPath $zip
    } finally {
        Remove-Item -LiteralPath $portable -Recurse
    }
    $files += $signed, $zip
}
$files | Get-FileHash -Algorithm SHA256 | ForEach-Object {
    '{0}  {1}' -f $_.Hash.ToLowerInvariant(), (Split-Path -Leaf $_.Path)
} | Set-Content -LiteralPath (Join-Path $output 'SHA256SUMS.txt') -Encoding Ascii
Write-Output $output
