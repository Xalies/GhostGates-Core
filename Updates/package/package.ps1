# Build the two signed goggles update assets inside an exported Core tree.
# Only the pinned DER public key belongs in the initial installer.
param(
    [Parameter(Mandatory)][string]$Root,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$PublicKey
)
$ErrorActionPreference = 'Stop'
$rootPath = (Resolve-Path -LiteralPath $Root).ProviderPath
$dist = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$keyPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($PublicKey)
& java --source 17 "$PSScriptRoot/CorePackage.java" $rootPath $Version $dist $keyPath
if ($LASTEXITCODE) { throw 'Core update packaging failed.' }
