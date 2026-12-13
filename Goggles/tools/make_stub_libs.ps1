# Make link-only stand-ins for DJI's libduml_hal.so and libduml_fb.so, for building without goggles (CI).
# ghostgates, ghostgates_probe and g3display call DJI's display HAL; on the goggles the real libraries (same SONAME) are
# loaded at run time, so these stubs only have to carry the function names. Every stub returns -1: they are
# never shipped or run. If the goggles code starts calling another DJI function, the link fails with an
# undefined symbol: add its name below.
#   powershell -File Goggles\tools\make_stub_libs.ps1 [-Out <deps folder>]   (default: GhostGates\deps)
param([string]$Out = "$PSScriptRoot\..\..\deps")
$ErrorActionPreference = 'Stop'
$sdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } elseif ($env:ANDROID_HOME) { $env:ANDROID_HOME } else { "$env:LOCALAPPDATA\Android\Sdk" }
$ndk = if ($env:GHOSTGATES_NDK) { $env:GHOSTGATES_NDK } else { (Get-ChildItem "$sdk\ndk" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName }
$cc = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android28-clang.cmd'
$marker = 'ghostgates link-only stub'
$libs = @{
    'libduml_hal.so' = @('duss_hal_initialize', 'duss_hal_device_open', 'duss_hal_device_close',
        'duss_hal_attach_disp', 'duss_hal_detach_disp', 'duss_hal_attach_ion_mem', 'duss_hal_detach_ion_mem',
        'duss_hal_display_open', 'duss_hal_display_close', 'duss_hal_display_aquire_plane',
        'duss_hal_display_release_plane', 'duss_hal_display_plane_blending_set', 'duss_hal_display_port_enable',
        'duss_hal_display_push_frame', 'duss_hal_mem_sync')
    'libduml_fb.so'  = @('fb_mem_init', 'fb_mem_alloc_with_info')
}
$dir = Join-Path ([IO.Path]::GetFullPath($Out)) 'g3libs'
New-Item -ItemType Directory -Force $dir | Out-Null
$tmp = Join-Path ([IO.Path]::GetTempPath()) "ghostgates-stubs-$PID"
New-Item -ItemType Directory -Force $tmp | Out-Null
foreach ($lib in $libs.Keys) {
    $target = Join-Path $dir $lib
    # never replace the real libraries pulled from a pilot's goggles (tools\fetch_deps.ps1)
    if ((Test-Path $target) -and -not ([IO.File]::ReadAllText($target) -match $marker)) {
        Write-Host "keeping $target (the real library from the goggles)"
        continue
    }
    $src = Join-Path $tmp ($lib -replace '\.so$', '.c')
    $body = "/* $marker for $lib */`nconst char ghostgates_stub_marker[] = `"$marker`";`n"
    foreach ($fn in $libs[$lib]) { $body += "int $fn(void) { return -1; }`n" }
    [IO.File]::WriteAllText($src, $body)
    & $cc -O2 -shared -fPIC "-Wl,-soname,$lib" -o $target $src
    if ($LASTEXITCODE) { throw "building the $lib stub failed ($LASTEXITCODE)" }
    Write-Host "stub $target ($($libs[$lib].Count) functions)"
}
Remove-Item -Recurse -Force $tmp
