# Build the tools bundled with both signed Core apps in an exported tree.
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$PublicKey
)
$ErrorActionPreference = 'Stop'
$root = (Get-Item $PSScriptRoot).Parent.FullName
foreach ($path in 'Android/app/src/addons', 'PC/src/addons', 'PC/electron/addons', 'Goggles/src/addons') {
    if (Test-Path -LiteralPath "$root/$path") { throw 'Use an exported Core tree for the Core updater.' }
}
if ($Version -notmatch '^(0|[1-9][0-9]{0,8})(\.(0|[1-9][0-9]?)){2}$' -or $Version -eq '0.0.0') {
    throw 'Invalid Core version.'
}
$pin = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $PublicKey).ProviderPath)
if ($pin.Length -lt 64 -or $pin.Length -gt 4096) { throw 'Missing Core release public key.' }
$encoded = [Convert]::ToBase64String($pin)
$dest = "$root/Goggles/out/core-updates"
New-Item -ItemType Directory -Force $dest | Out-Null
if (Test-Path -LiteralPath "$dest/core.version") { Remove-Item -LiteralPath "$dest/core.version" }
$sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } elseif ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { "$env:LOCALAPPDATA\Android\Sdk" }
$ndk = if ($env:GHOSTGATES_NDK) { $env:GHOSTGATES_NDK } else { (Get-ChildItem "$sdk\ndk" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName }
$bin = "$ndk\toolchains\llvm\prebuilt\windows-x86_64\bin"
$deps = if ($env:GHOSTGATES_DEPS) { $env:GHOSTGATES_DEPS } else { "$root\deps" }
$flags = @('-DGG_CORE_UPDATES', '-O2', '-Wall', '-Wextra', '-Werror', '-s')
& "$bin\aarch64-linux-android28-clang.cmd" @flags -std=c11 -D_GNU_SOURCE -shared -fPIC "$root/WiFi/src/entry.c" -o "$dest/wifi-row.so" -ldl -lm
if ($LASTEXITCODE) { throw 'Core menu entry build failed.' }
& "$bin\aarch64-linux-android28-clang++.cmd" @flags -std=c++17 -static-libstdc++ "$root/WiFi/src/panel.cpp" -o "$dest/wifi-panel" "$deps\g3libs\libduml_hal.so" "$deps\g3libs\libduml_fb.so" '-Wl,--allow-shlib-undefined'
if ($LASTEXITCODE) { throw 'Core panel build failed.' }
$os, $arch, $cgo = $env:GOOS, $env:GOARCH, $env:CGO_ENABLED
Push-Location "$PSScriptRoot/updater"
try {
    # Standalone Linux arm64 executable, no Android runtime dependencies.
    $env:GOOS = 'linux'
    $env:GOARCH = 'arm64'
    $env:CGO_ENABLED = '0'
    & go build -mod=readonly -trimpath -buildvcs=false -ldflags "-s -w -X main.pinnedSPKI=$encoded" -o "$dest/core-updater" .
    if ($LASTEXITCODE) { throw 'Core updater build failed.' }
} finally {
    $env:GOOS, $env:GOARCH, $env:CGO_ENABLED = $os, $arch, $cgo
    Pop-Location
}
foreach ($script in "$root/WiFi/session.sh", "$PSScriptRoot/companion.sh") {
    $name = Split-Path $script -Leaf
    [IO.File]::WriteAllText("$dest/$name", [IO.File]::ReadAllText($script).Replace([string][char]13, ''))
}
[IO.File]::WriteAllText("$dest/core.version", $Version + [char]10, [Text.Encoding]::ASCII)
Get-ChildItem -LiteralPath $dest | Select-Object Name, Length
