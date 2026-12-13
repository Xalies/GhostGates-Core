# Build the GhostGates PC app (Electron + Vite + Three.js).
#
#   .\build.ps1                install deps if needed, then build the Windows installer + portable EXE (release\)
#   .\build.ps1 -Dev           run the desktop dev app with live reload (no packaging)
#   .\build.ps1 -Clean         delete node_modules, dist and release first, for a fresh build
#   .\build.ps1 -Goggles       also (re)build the goggles binaries first (needs the Android NDK + DJI deps)
#   .\build.ps1 -SkipInstall   assume node_modules is already good; skip npm install
#
# The app streams to the goggles using binaries from the Goggles folder
# (..\Goggles\out: g3display and g3cap-pc), built by ..\Goggles\build.ps1; the installer carries them.
param(
    [switch]$Dev,
    [switch]$Clean,
    [switch]$Goggles,
    [switch]$SkipInstall
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
Set-Location $here

$gogglesBuild = Join-Path $here '..\Goggles\build.ps1'
$gogglesOut   = Join-Path $here '..\Goggles\out'

function Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }

if (-not (Get-Command node -ErrorAction SilentlyContinue)) {
    throw 'Node.js not found on PATH. Install Node.js 22.12 or later.'
}

if ($Goggles) {
    if (-not (Test-Path $gogglesBuild)) {
        throw "Goggles build script not found at $gogglesBuild. Expected it in the Goggles folder next to PC."
    }
    Step 'Building the goggles binaries (ghostgates)'
    pwsh -NoProfile -File $gogglesBuild
    if ($LASTEXITCODE) { throw "Goggles build failed ($LASTEXITCODE)." }
    pwsh -NoProfile -File $gogglesBuild -CaptureOnly   # g3cap-pc, the capture for the PC
    if ($LASTEXITCODE) { throw "Goggles capture build failed ($LASTEXITCODE)." }
}

if ($Clean) {
    Step 'Cleaning node_modules, dist and release'
    foreach ($dir in 'node_modules', 'dist', 'release') {
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    }
}

if (-not $SkipInstall -and -not (Test-Path 'node_modules')) {
    Step 'Installing dependencies (npm install)'
    npm install
    if ($LASTEXITCODE) { throw "npm install failed ($LASTEXITCODE)." }
}

if ($Dev) {
    Step 'Starting the desktop dev app (Ctrl+C to stop)'
    npm run electron:dev
    return
}

# The installer builds fine without the goggles binaries, but then it can't stream to the goggles.
foreach ($bin in 'g3display', 'g3cap-pc') {
    if (-not (Test-Path (Join-Path $gogglesOut $bin))) {
        Write-Warning "$bin not found in $gogglesOut. The installer will still build, but without it, so it can't stream to the goggles. Run with -Goggles first."
    }
}

# without the add-ons (src/addons, electron/addons) this is GhostGates Core PC: its own name, so both can be installed
$core = -not (Test-Path 'src\addons') -and -not (Test-Path 'electron\addons')
if ($core) {
    Step 'Building GhostGates Core PC: the Windows installer and portable EXE'
    npm run package:win -- --config electron-builder.core.yml
} else {
    Step 'Building the Windows installer and portable EXE'
    npm run package:win
}
if ($LASTEXITCODE) { throw "package:win failed ($LASTEXITCODE)." }

Step 'Done. Output in release\:'
Get-ChildItem release\*.exe | Select-Object Name, @{ n = 'MB'; e = { [math]::Round($_.Length / 1MB, 1) } } | Format-Table -AutoSize
