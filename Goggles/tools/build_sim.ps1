# Build tools\out\ghostgates_sim (the core with a simulated drone, see ghostgates_sim.c) for an arm64 Android phone with
# the NDK, and run it there over adb when -Run is given: frames come back as PNG in tools\out\sim.
#   powershell -File tools\build_sim.ps1 [-Run race,train,rings,hold,bugs,draw,freehand,chase,orbit,dogfight,p2p,menu] [-Serial <adb serial>]
param([string[]]$Run = @(), [string]$Serial = '')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$ndk = Get-ChildItem "$env:LOCALAPPDATA\Android\Sdk\ndk" -Directory | Sort-Object Name -Descending | Select-Object -First 1
$cc = Join-Path $ndk.FullName 'toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android28-clang.cmd'
$out = "$here\out"
New-Item -ItemType Directory -Force $out | Out-Null
& $cc -O2 -Wall -Wextra -std=c11 -D_GNU_SOURCE -o "$out\ghostgates_sim" "$here\ghostgates_sim.c" "$here\..\src\ghostgates_core.c" -lm
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
$Run = @($Run | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if (-not $Run.Count) { return }
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
$s = if ($Serial) { @('-s', $Serial) } else { @() }
$dev = '/data/local/tmp/g3sim'
& $adb @s shell "rm -rf $dev; mkdir -p $dev" | Out-Null
& $adb @s push "$out\ghostgates_sim" "$dev/" | Out-Null
& $adb @s shell "chmod 755 $dev/ghostgates_sim" | Out-Null
$sim = "$out\sim"
New-Item -ItemType Directory -Force $sim | Out-Null
foreach ($sc in $Run) {
    Get-ChildItem "$sim\${sc}_*.png" -ErrorAction SilentlyContinue | ForEach-Object { [IO.File]::Delete($_.FullName) }
    & $adb @s shell "cd $dev && ./ghostgates_sim $sc . > $sc.log 2>&1; grep -E 'sim |result|run|lap |rings|bugs:|dogfight|hold|mode|menu|sync|MISSED' $sc.log | tail -40"
    & $adb @s pull "$dev/$sc.log" "$sim\" | Out-Null
    foreach ($f in @(& $adb @s shell "ls $dev/${sc}_*.ppm 2>/dev/null")) {
        if ($f -and $f.Trim()) { & $adb @s pull $f.Trim() "$sim\" | Out-Null }
    }
}
python -I "$here\ppm2png.py" $sim
