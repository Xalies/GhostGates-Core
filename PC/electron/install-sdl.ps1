param([ValidateSet('x64', 'arm64')][string]$Architecture)

$ErrorActionPreference = 'Stop'
$version = '3.4.20'
$platform = if ($Architecture) { $Architecture } else { node -p 'process.arch' }
$checksums = @{
    x64 = '368bed8b24e44ad9ea372990814f2343fcfb9e468abb7f8f4a3bc146c7304752'
    arm64 = '51c292eafc114ea3c63519fa2f5413a486979769d5444a636296f8a61c737267'
}
if (-not $checksums.ContainsKey($platform)) { throw "Unsupported SDL3 architecture: $platform" }

$asset = "SDL3-$version-win32-$platform.zip"
$vendor = Join-Path $PSScriptRoot 'vendor'
New-Item -ItemType Directory -Force -Path $vendor | Out-Null
$archive = Join-Path $vendor $asset
Invoke-WebRequest -UseBasicParsing -Uri "https://github.com/libsdl-org/SDL/releases/download/release-$version/$asset" -OutFile $archive
$sha = [System.Security.Cryptography.SHA256]::Create()
$inputStream = [System.IO.File]::OpenRead($archive)
try {
    $hash = [System.BitConverter]::ToString($sha.ComputeHash($inputStream)).Replace('-', '')
} finally {
    $inputStream.Dispose()
    $sha.Dispose()
}
if ($hash -ne $checksums[$platform]) {
    throw 'The SDL3 release did not match its published SHA-256.'
}
# Windows' own tar: Git's, if first on PATH, takes C: for a host name. -m: some drives refuse the archive's file times
& (Join-Path $env:SystemRoot 'System32\tar.exe') -xmf $archive -C $vendor
if ($LASTEXITCODE -ne 0) { throw 'Could not extract the SDL3 release.' }
Remove-Item -LiteralPath $archive
if (-not (Test-Path -LiteralPath (Join-Path $vendor 'SDL3.dll'))) { throw 'The release did not contain SDL3.dll.' }
Write-Output "SDL $version installed for GhostGates PC."
