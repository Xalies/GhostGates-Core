# Purely local fixture build. All keys below are disposable, all binaries synthetic.
# Pass -Fixture <empty-directory> to keep a signed sample and public key for the updater tests.
param([string]$Fixture)
$ErrorActionPreference = 'Stop'
$tmp = [IO.Path]::GetTempPath()
$dir = Join-Path $tmp ('gg-package-' + [guid]::NewGuid().ToString('N'))
$root = Join-Path $dir 'Core sample'
$src = Join-Path $root 'Goggles/out'
$build = Join-Path $dir 'out'
$pin = Join-Path $dir 'core-public.der'
$password = [guid]::NewGuid().ToString('N')
if ($Fixture -and (Test-Path -LiteralPath $Fixture) -and (Get-ChildItem -LiteralPath $Fixture -Force)) {
    throw 'Use an empty fixture directory'
}

function Invoke-FixtureTool([string]$Program, [string[]]$Arguments, [switch]$MissingKey, [switch]$ExpectFailure) {
    $start = [Diagnostics.ProcessStartInfo]::new($Program)
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $start.ArgumentList.Add($arg) }
    $start.Environment['GHOSTGATES_KEYSTORE'] = $ks
    $start.Environment['GHOSTGATES_KEYSTORE_PASSWORD'] = $password
    $start.Environment['GHOSTGATES_KEY_ALIAS'] = 'fixture'
    $start.Environment['GHOSTGATES_KEY_PASSWORD'] = $password
    if ($MissingKey) { [void]$start.Environment.Remove('GHOSTGATES_KEYSTORE') }
    $p = [Diagnostics.Process]::Start($start)
    $msg = $p.StandardError.ReadToEnd()
    $p.WaitForExit()
    if (($p.ExitCode -ne 0) -ne $ExpectFailure.IsPresent) {
        throw "Unexpected $Program exit code $($p.ExitCode) $msg"
    }
}

try {
    [void][IO.Directory]::CreateDirectory($src)
    foreach ($file in 'Android/app/build.gradle.kts','PC/package.json','Goggles/src/ghostgates.c') {
        $path = Join-Path $root $file
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        [IO.File]::WriteAllText($path, 'fixture')
    }
    $elf = [byte[]]::new(96)
    [Convert]::FromHexString('7F454C460201010000000000000000000300B70001000000').CopyTo($elf, 0)
    foreach ($name in 'ghostgates','ghostgateshook.so','g3cap','g3vidhook.so') {
        [IO.File]::WriteAllBytes((Join-Path $src $name), $elf)
    }
    foreach ($name in 'ghostgates.sh','g3vid.sh') {
        [IO.File]::WriteAllText((Join-Path $src $name), "#!/system/bin/sh`nexit 0`n")
    }
    [IO.File]::WriteAllBytes((Join-Path $src 'ghostgates-avata-2.jpg'), [Convert]::FromHexString('FFD8FFE000104A4649460001FFD9'))
    [IO.File]::WriteAllText((Join-Path $src 'never-pack-this.txt'), 'test of the fixed allow-list')
    $tool = @('-NoProfile','-File',"$PSScriptRoot/package.ps1",'-Root',$root,'-Version','0.3.36','-Out',$build,'-PublicKey',$pin)
    foreach ($kind in 'RSA','EC') {
        $ks = Join-Path $dir "temporary-$kind.jks"
        $size = if ($kind -eq 'RSA') { '2048' } else { '256' }
        $store = if ($kind -eq 'RSA') { 'JKS' } else { 'PKCS12' }
        Invoke-FixtureTool keytool @('-genkeypair','-storetype',$store,'-keystore',$ks,'-alias','fixture',
            '-dname','CN=Fixture','-keyalg',$kind,'-keysize',$size,'-validity','1','-noprompt',
            '-storepass:env','GHOSTGATES_KEYSTORE_PASSWORD','-keypass:env','GHOSTGATES_KEY_PASSWORD')
        Invoke-FixtureTool pwsh $tool
        $archive = Join-Path $build 'GhostGates-Core-Goggles-0.3.36.zip'
        $zip = [IO.Compression.ZipFile]::OpenRead($archive)
        try {
            if ($zip.Entries.Count -ne 7 -or $zip.GetEntry('never-pack-this.txt')) { throw 'Wrong archive contents' }
        } finally { $zip.Dispose() }
        $text = [IO.File]::ReadAllText((Join-Path $build 'core-update.txt'))
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash.ToLowerInvariant()
        $header = "GhostGates-Core-v1`n0.3.36`n$((Get-Item -LiteralPath $archive).Length)`n$hash`n"
        if (!$text.StartsWith($header) -or $text -cnotmatch '\n[A-Za-z0-9+/]+={0,2}\n\z') { throw 'Malformed manifest' }
        $signature = [Convert]::FromBase64String($text.Substring($header.Length))
        $key = if ($kind -eq 'RSA') { [Security.Cryptography.RSA]::Create() } else { [Security.Cryptography.ECDsa]::Create() }
        try {
            $bytesRead = 0
            $key.ImportSubjectPublicKeyInfo([IO.File]::ReadAllBytes($pin), [ref]$bytesRead)
            $sha = [Security.Cryptography.HashAlgorithmName]::SHA256
            foreach ($changed in $false,$true) {
                $message = [Text.Encoding]::ASCII.GetBytes($header)
                if ($changed) { $message[0] = 0 }
                $valid = if ($kind -eq 'RSA') {
                    $key.VerifyData($message, $signature, $sha, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
                } else {
                    $key.VerifyData($message, $signature, $sha, [Security.Cryptography.DSASignatureFormat]::Rfc3279DerSequence)
                }
                if ($valid -eq $changed) { throw "$kind signature test failed" }
            }
        } finally { $key.Dispose() }
        if ($Fixture -and $kind -eq 'RSA') {
            $dest = [IO.Directory]::CreateDirectory((Join-Path $Fixture 'dist')).FullName
            Copy-Item -LiteralPath $archive,(Join-Path $build 'core-update.txt') -Destination $dest
            Copy-Item -LiteralPath $pin -Destination $Fixture
            Write-Host "RSA sample ready in $Fixture"
        }
    }
    Invoke-FixtureTool pwsh $tool -MissingKey -ExpectFailure
    Invoke-FixtureTool pwsh ($tool -replace '^0\.3\.36$','0.03.36') -ExpectFailure
    $original = (Get-FileHash -LiteralPath (Join-Path $build 'core-update.txt')).Hash
    $launcher = Join-Path $src 'ghostgates.sh'
    [IO.File]::WriteAllText($launcher, "#!/system/bin/sh`r`nexit 0`r`n")
    Invoke-FixtureTool pwsh $tool -ExpectFailure
    [IO.File]::WriteAllText($launcher, "#!/system/bin/sh`nexit 0`n")
    [void][IO.Directory]::CreateDirectory((Join-Path $root 'Goggles/src/addons'))
    Invoke-FixtureTool pwsh $tool -ExpectFailure
    if ((Get-FileHash -LiteralPath (Join-Path $build 'core-update.txt')).Hash -ne $original) {
        throw 'A failed signing attempt changed the previous manifest'
    }
    Write-Host 'Core package tests passed'
} finally {
    $path = [IO.Path]::GetFullPath($dir)
    if ([IO.Path]::GetDirectoryName($path) -eq [IO.Path]::TrimEndingDirectorySeparator($tmp) -and
        [IO.Path]::GetFileName($path) -match '^gg-package-[a-f0-9]{32}$' -and (Test-Path -LiteralPath $path)) {
        Remove-Item -LiteralPath $path -Recurse -Force
    }
}
