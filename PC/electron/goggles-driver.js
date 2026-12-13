// Windows: the goggles' DUML interface (MI_04, bulk OUT 0x04 / IN 0x85) must be owned by WinUSB so the
// app can send the root command. Tools such as Zadig can leave libusb0 on it. installWinUsb() fixes that
// with one UAC prompt, reusing a staged WinUSB package or creating a locally signed one, and logs each step.

import { execFile } from 'node:child_process';
import { mkdirSync, readFileSync } from 'node:fs';
import { dirname } from 'node:path';
import { promisify } from 'node:util';

const runFile = promisify(execFile);
export const DUML_HWID = 'USB\\VID_2CA3&PID_0020&MI_04';

function log(...args) { console.log('[goggles-driver]', ...args); }

export async function dumlInterfaceDriver() {
  if (process.platform !== 'win32') return null;
  const { stdout } = await runFile('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
    `$d = Get-PnpDevice -PresentOnly -InstanceId '${DUML_HWID}\\*' -ErrorAction SilentlyContinue | Select-Object -First 1;` +
    ` if ($d) { (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_Service).Data }`,
  ], { windowsHide: true, timeout: 5000 });
  return stdout.trim() || null;
}

function elevatedScript(logPath) {
  const quotedLog = logPath.replaceAll("'", "''");
  return String.raw`
$ErrorActionPreference = 'Stop'
$log = '${quotedLog}'
function Log($m) { "$(Get-Date -Format o) $m" | Out-File -FilePath $log -Append -Encoding utf8 }
try {
  $hwid = '${DUML_HWID}'
  Log "elevated WinUSB install started for $hwid"
  $dev = Get-PnpDevice -PresentOnly -InstanceId "$hwid\*" -ErrorAction SilentlyContinue | Select-Object -First 1
  if (-not $dev) { throw 'The goggles DUML interface (MI_04) is not connected.' }
  $before = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Service).Data
  Log "device $($dev.InstanceId) current driver: $before"

  Add-Type -Namespace GhostGates -Name NewDev -MemberDefinition '[DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern bool UpdateDriverForPlugAndPlayDevices(IntPtr hwnd, string hardwareId, string fullInfPath, uint installFlags, out bool rebootRequired);'

  $pattern = [regex]::Escape('VID_2CA3&PID_0020&MI_04')
  $inf = Get-ChildItem "$env:windir\INF\oem*.inf" | Where-Object {
    $t = Get-Content -LiteralPath $_.FullName -Raw -ErrorAction SilentlyContinue
    $t -match $pattern -and $t -match 'winusb\.inf' -and $t -notmatch 'libusb0'
  } | Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName

  if ($inf) {
    Log "using staged WinUSB package $inf"
  } else {
    Log 'no staged WinUSB package for MI_04; creating a signed local package'
    $dir = Join-Path $env:ProgramData 'ghostgates\goggles-winusb'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Get-ChildItem -LiteralPath $dir | Remove-Item -Force
    $inf = Join-Path $dir 'ghostgates_goggles_duml.inf'
    $cat = Join-Path $dir 'ghostgates_goggles_duml.cat'
    $text = @'
[Version]
Signature   = "$Windows NT$"
Class       = USBDevice
ClassGUID   = {88BAE032-5A81-49F0-BC3D-A4FF138216D6}
Provider    = %Provider%
CatalogFile = ghostgates_goggles_duml.cat
DriverVer   = 12/07/2026,1.0.0.0

[Manufacturer]
%Provider% = Goggles,NTamd64,NTarm64

[Goggles.NTamd64]
%DeviceName% = Install, USB\VID_2CA3&PID_0020&MI_04

[Goggles.NTarm64]
%DeviceName% = Install, USB\VID_2CA3&PID_0020&MI_04

[Install]
Include = winusb.inf
Needs   = WINUSB.NT

[Install.Services]
Include = winusb.inf
Needs   = WINUSB.NT.Services

[Install.HW]
AddReg = Install.AddReg

[Install.AddReg]
HKR,,DeviceInterfaceGUIDs,0x10000,"{6D5C2E31-8B7A-4F0E-9C3B-2A1D4E5F6071}"

[Strings]
Provider   = "ghostgates"
DeviceName = "DJI Goggles 3 DUML (ghostgates)"
'@
    [IO.File]::WriteAllText($inf, $text, [Text.Encoding]::ASCII)
    New-FileCatalog -Path $inf -CatalogFilePath $cat -CatalogVersion 2.0 | Out-Null
    Log "catalog written: $cat"
    $cert = New-SelfSignedCertificate -Subject 'CN=ghostgates goggles USB driver' -Type CodeSigningCert -CertStoreLocation Cert:\LocalMachine\My -NotAfter (Get-Date).AddYears(20)
    try {
      $sig = Set-AuthenticodeSignature -FilePath $cat -Certificate $cert -HashAlgorithm SHA256
      Log "catalog signature: $($sig.Status) $($sig.StatusMessage)"
      $public = New-Object Security.Cryptography.X509Certificates.X509Certificate2 (,$cert.RawData)
      foreach ($name in 'Root', 'TrustedPublisher') {
        $store = New-Object Security.Cryptography.X509Certificates.X509Store $name, 'LocalMachine'
        $store.Open('ReadWrite'); $store.Add($public); $store.Close()
        Log "trusted local publisher certificate in LocalMachine\$name ($($cert.Thumbprint))"
      }
    } finally {
      Remove-Item -LiteralPath $cert.PSPath -DeleteKey
      Log 'signing key deleted'
    }
  }

  $reboot = $false
  if (-not [GhostGates.NewDev]::UpdateDriverForPlugAndPlayDevices([IntPtr]::Zero, $hwid, $inf, 1, [ref]$reboot)) {
    $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
    throw ('UpdateDriverForPlugAndPlayDevices failed: 0x{0:X8} {1}' -f $code, (New-Object ComponentModel.Win32Exception $code).Message)
  }
  Start-Sleep -Seconds 1
  $dev = Get-PnpDevice -PresentOnly -InstanceId "$hwid\*" -ErrorAction SilentlyContinue | Select-Object -First 1
  $after = if ($dev) { (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Service).Data } else { 'device re-enumerating' }
  Log "driver now: $after; reboot required: $reboot"
  if ($dev -and $after -ne 'WinUSB') { throw "Windows kept the $after driver on MI_04." }
  Log 'done'
  exit 0
} catch {
  Log "FAILED: $($_.Exception.Message)"
  exit 1
}
`;
}

function readLog(path, from) {
  try { return readFileSync(path, 'utf8').slice(from); } catch { return ''; }
}

export async function installWinUsb(logPath) {
  mkdirSync(dirname(logPath), { recursive: true });
  const start = readLog(logPath, 0).length;
  const encoded = Buffer.from(elevatedScript(logPath), 'utf16le').toString('base64');
  const launcher = "$p = Start-Process -FilePath powershell.exe -Verb RunAs -WindowStyle Hidden -Wait -PassThru " +
    `-ArgumentList '-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-EncodedCommand','${encoded}'; exit $p.ExitCode`;
  log('requesting administrator approval; log:', logPath);
  let failure;
  try {
    await runFile('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', launcher],
      { windowsHide: true, timeout: 180_000, maxBuffer: 256 * 1024 });
  } catch (error) {
    failure = error;
  }
  const output = readLog(logPath, start).trim();
  if (output) for (const line of output.split(/\r?\n/)) log(line);
  if (failure) {
    const stderr = String(failure.stderr || '');
    log('elevated step failed:', stderr.trim() || failure.message);
    if (/canceled by the user/i.test(stderr)) throw new Error('Administrator approval was declined. The USB driver was not changed.');
    const reason = output.split(/\r?\n/).reverse().find(line => line.includes('FAILED:'))?.replace(/^.*FAILED:\s*/, '');
    throw new Error(`USB driver install failed: ${reason || stderr.trim() || failure.message} (log: ${logPath})`);
  }
}
