# Build the ghostgates binaries for the Goggles 3 (arm64, API 28). Links DJI's own libs (see $deps below).
#   out\ghostgates_probe   plane-6 overlay spike (a test square)
#   out\ghostgates         AR renderer: gates, lap timer, ghost, centipede (ghostgates.c + ghostgates_core.c)
#   out\ghostgateshook.so  telemetry tap, LD_PRELOAD into dji_glasses
#   out\g3vidhook.so drone live video tap (H.265 on 127.0.0.1:43211), LD_PRELOAD into dji_media_server
#   out\g3vid.sh     its launcher (on/off/status)
#   out\ghostgates.sh      launcher that always restores DJI's services
param([switch]$CaptureOnly, [string]$Version)

$ErrorActionPreference = 'Stop'
# the NDK: $env:GHOSTGATES_NDK, else the newest in the Android SDK ($env:ANDROID_SDK_ROOT / ANDROID_HOME, else the default)
$sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } elseif ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { "$env:LOCALAPPDATA\Android\Sdk" }
$ndk = if ($env:GHOSTGATES_NDK) { $env:GHOSTGATES_NDK } else { (Get-ChildItem "$sdk\ndk" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName }
$cc = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android28-clang.cmd'
$here = $PSScriptRoot
# deps: DJI's libduml_hal.so + libduml_fb.so (g3libs\) and an arm64 static libjpeg-turbo (jpeg\). Without goggles
# (CI), tools\make_stub_libs.ps1 makes link-only stand-ins for the two DJI libraries.
# $env:GHOSTGATES_DEPS, else ..\deps (made by tools\fetch_deps.ps1), else ..\g3view (the DJI Goggles 3 tree).
$deps = if ($env:GHOSTGATES_DEPS) { $env:GHOSTGATES_DEPS } elseif (Test-Path "$here\..\deps") { "$here\..\deps" } else { "$here\..\g3view" }
$libs = "$deps\g3libs"
New-Item -ItemType Directory -Force "$here\out" | Out-Null
if (-not $CaptureOnly) {
    # A release tag or workflow override can differ from the source tree's version.
    if (!$Version) { $Version = (Get-Content -LiteralPath "$here\..\PC\package.json" -Raw | ConvertFrom-Json).version }
    if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') { throw 'Expected a major.minor.patch goggles version.' }
    # The NDK .cmd wrapper needs escaped quotes to pass a string literal to clang.
    $versionFlag = '-DGG_VERSION=\"{0}\"' -f $Version
    $picture = "$here\wallpapers\ghostgates-avata-2.jpg"
    & "$here\tools\check_wallpaper.ps1" -Path $picture
    Copy-Item -LiteralPath $picture -Destination "$here\out\ghostgates-avata-2.jpg" -ErrorAction Stop
    foreach ($b in 'ghostgates_probe', 'ghostgates') {
        $extra = if ($b -eq 'ghostgates') { "$here\src\ghostgates_core.c", $versionFlag } else { @() }
        & $cc -O2 -Wall -std=c11 -D_GNU_SOURCE -o "$here\out\$b" "$here\src\$b.c" $extra `
            "$libs\libduml_hal.so" "$libs\libduml_fb.so" -lm "-Wl,--allow-shlib-undefined"
        if ($LASTEXITCODE) { throw "build $b failed ($LASTEXITCODE)" }
    }
    & $cc -O2 -Wall -std=c11 -D_GNU_SOURCE -shared -fPIC -o "$here\out\ghostgateshook.so" "$here\src\ghostgateshook.c" -ldl
    if ($LASTEXITCODE) { throw "build ghostgateshook failed ($LASTEXITCODE)" }
    & $cc -O2 -Wall -std=c11 -D_GNU_SOURCE -shared -fPIC -o "$here\out\g3vidhook.so" "$here\src\g3vidhook.c" -ldl
    if ($LASTEXITCODE) { throw "build g3vidhook failed ($LASTEXITCODE)" }
}
# live view grabber for the GhostGates app (static libjpeg-turbo from $deps\jpeg)
$captureName = if ($CaptureOnly) { 'g3cap-pc' } else { 'g3cap' }
& $cc -O2 -s -Wall -std=c11 -D_GNU_SOURCE "-I$deps\jpeg\include" -o "$here\out\$captureName" "$here\src\g3cap.c" `
    "$deps\jpeg\lib\libturbojpeg.a"
if ($LASTEXITCODE) { throw "build g3cap failed ($LASTEXITCODE)" }
# display receiver for the PC app (libjpeg-turbo + DJI HAL)
& $cc -O2 -s -Wall -std=c11 -D_GNU_SOURCE -D__ANDROID__ "-I$deps\jpeg\include" `
    -o "$here\out\g3display" "$here\src\g3display.c" `
    "$deps\jpeg\lib\libturbojpeg.a" "$libs\libduml_hal.so" "$libs\libduml_fb.so" `
    -lm "-Wl,--allow-shlib-undefined"
if ($LASTEXITCODE) { throw "build g3display failed ($LASTEXITCODE)" }
if ($CaptureOnly) {
    Get-Item "$here\out\$captureName", "$here\out\g3display" | Select-Object Name, Length
    return
}
foreach ($sh in 'ghostgates.sh', 'g3vid.sh') {
    $t = [IO.File]::ReadAllText("$here\src\$sh").Replace("`r`n", "`n")
    [IO.File]::WriteAllText("$here\out\$sh", $t)
}
Get-Item "$here\out\*" | Select-Object Name, Length
