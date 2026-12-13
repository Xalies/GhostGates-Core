# Fetch what Goggles\build.ps1 links but this repo cannot ship, into ..\..\deps (next to Goggles\ and Android\):
#   deps\g3libs\libduml_hal.so, libduml_fb.so   DJI's display libs, pulled from YOUR goggles over adb
#                                               (rooted, see Android\README.md). They are DJI's: never commit them.
#   deps\jpeg\                                   libjpeg-turbo 3.1.1, static arm64 (API 28), built from source
# Needs: adb on PATH (or $env:ADB), git, the Android SDK with an NDK and its cmake 3.22.1 (ninja).
#   pwsh -File Goggles\tools\fetch_deps.ps1 [-Serial <goggles adb serial>] [-SkipLibs] [-SkipJpeg]
param([string]$Serial, [switch]$SkipLibs, [switch]$SkipJpeg)
$ErrorActionPreference = 'Stop'
$deps = [IO.Path]::GetFullPath("$PSScriptRoot\..\..\deps")
$sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } elseif ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { "$env:LOCALAPPDATA\Android\Sdk" }
New-Item -ItemType Directory -Force "$deps\g3libs" | Out-Null

if (-not $SkipLibs) {
    $adb = if ($env:ADB) { $env:ADB } else { 'adb' }
    $sel = if ($Serial) { @('-s', $Serial) } else { @() }
    foreach ($l in 'libduml_hal.so', 'libduml_fb.so') {
        & $adb @sel pull "/system/lib64/$l" "$deps\g3libs\$l"
        if ($LASTEXITCODE) { throw "adb pull /system/lib64/$l failed: are the goggles connected and rooted?" }
    }
}

if (-not $SkipJpeg) {
    $ndk = if ($env:GHOSTGATES_NDK) { $env:GHOSTGATES_NDK } else { (Get-ChildItem "$sdk\ndk" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName }
    $cmakeBin = "$sdk\cmake\3.22.1\bin"
    $src = "$deps\src\libjpeg-turbo"
    if (-not (Test-Path $src)) {
        git clone --depth 1 --branch 3.1.1 https://github.com/libjpeg-turbo/libjpeg-turbo.git $src
        if ($LASTEXITCODE) { throw 'git clone libjpeg-turbo failed' }
    }
    $b = "$deps\src\build-jpeg"
    & "$cmakeBin\cmake.exe" -S $src -B $b -G Ninja "-DCMAKE_MAKE_PROGRAM=$cmakeBin\ninja.exe" `
        "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" -DANDROID_ABI=arm64-v8a `
        -DANDROID_PLATFORM=android-28 -DCMAKE_BUILD_TYPE=Release -DENABLE_SHARED=OFF -DENABLE_STATIC=ON `
        -DWITH_TURBOJPEG=ON -DREQUIRE_SIMD=OFF "-DCMAKE_INSTALL_PREFIX=$deps\jpeg"
    if ($LASTEXITCODE) { throw 'cmake configure failed' }
    & "$cmakeBin\cmake.exe" --build $b --target install
    if ($LASTEXITCODE) { throw 'libjpeg-turbo build failed' }
}
Get-ChildItem "$deps\g3libs", "$deps\jpeg\lib" -File -ErrorAction SilentlyContinue | Select-Object FullName, Length
