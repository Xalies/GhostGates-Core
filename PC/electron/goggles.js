import { execFile, spawn } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { existsSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { appendFileSync, mkdirSync } from 'node:fs';
import { dirname } from 'node:path';
import { createFrameReader } from './g3cap.js';
import { coreRelease, createArState, deploy, prepareGogglesDisplay, readArState, sendCourses, softwareUpdates, startAr, whyFailed } from './goggles-ar.js';
import { dumlInterfaceDriver, installWinUsb } from './goggles-driver.js';
import { selinuxPermissive, sendRoot } from './goggles-root.js';

const runFile = promisify(execFile);
const DIR = '/data/local/tmp/ghostgates';
const PC_CAPTURE = `${DIR}/g3cap-pc`;
// goggles binaries: GhostGates/Goggles/out, from GhostGates/PC/electron/ (from source), or the installed app's
// resources/goggles (electron-builder.yml)
const LOCAL_CAPTURE = [
  fileURLToPath(new URL('../../Goggles/out/g3cap-pc', import.meta.url)),
  ...(process.resourcesPath ? [join(process.resourcesPath, 'goggles', 'g3cap-pc')] : []),
].find(path => existsSync(path)) ?? fileURLToPath(new URL('../../Goggles/out/g3cap-pc', import.meta.url));
// the folder with GhostGates itself for the goggles, the same two places
const LOCAL_AR = [
  fileURLToPath(new URL('../../Goggles/out', import.meta.url)),
  ...(process.resourcesPath ? [join(process.resourcesPath, 'goggles')] : []),
].find(path => existsSync(join(path, 'ghostgates'))) ?? fileURLToPath(new URL('../../Goggles/out', import.meta.url));
// a mode's name for `ghostgates cmd mode` (the goggles say if it has no such mode): one plain word, nothing a shell reads
const MODE = /^[a-z]{1,16}$/;
const COMMANDS = new Map([
  ['start', ['start']],
  ['abort', ['abort']],
  ['dropHere', ['drop', '0']],
  ['dropAhead', ['drop', '15']],
]);

async function windowsUsbPresence() {
  const { stdout } = await runFile('powershell.exe', [
    '-NoProfile', '-NonInteractive', '-Command',
    "[bool](Get-PnpDevice -PresentOnly -InstanceId 'USB\\VID_2CA3&PID_0020\\*' -ErrorAction SilentlyContinue)",
  ], { windowsHide: true, timeout: 3500 });
  return { present: stdout.trim() === 'True', adbInterface: null };
}

async function usbStatus() {
  try {
    const { default: { usb } } = await import('usb');
    // Read descriptors only. ADB and the goggles bridge own their interfaces.
    const device = await usb.findDeviceByIds(0x2ca3, 0x0020);
    if (!device) return { present: false, adbInterface: false };
    const adbInterface = device.configurations.some(config => config.interfaces.some(entry =>
      entry.alternates.some(alt => alt.interfaceClass === 0xff && alt.interfaceSubclass === 0x42 && alt.interfaceProtocol === 1)));
    return { present: true, adbInterface };
  } catch {
    return process.platform === 'win32' ? windowsUsbPresence().catch(() => null) : null;
  }
}


const exe = process.platform === 'win32' ? 'adb.exe' : 'adb';
const sdk = [process.env.ANDROID_HOME, process.env.ANDROID_SDK_ROOT,
  process.env.LOCALAPPDATA && join(process.env.LOCALAPPDATA, 'Android', 'Sdk')];
const adb = process.env.GHOSTGATES_ADB || sdk.filter(Boolean).map(dir => join(dir, 'platform-tools', exe)).find(existsSync) || exe;

async function runAdb(args, timeout = 7000) {
  try {
    const { stdout } = await runFile(adb, args, { timeout, windowsHide: true, maxBuffer: 256 * 1024 });
    return stdout.trim();
  } catch (error) {
    if (error.code === 'ENOENT') throw new Error('ADB was not found. Install Android Platform Tools or set GHOSTGATES_ADB.');
    if (error.killed) throw new Error('ADB timed out. Check the USB connection and refresh.');
    throw new Error((error.stderr || error.stdout || 'ADB command failed.').trim().slice(0, 500));
  }
}

export function createGoggles(coreVersion = null) {
  let devices = new Map();
  let stream;
  let liveRequest = 0;
  const ar = createArState();

  function target(serial) {
    if (typeof serial !== 'string' || devices.get(serial)?.state !== 'device') {
      throw new Error('Select an authorized ADB device.');
    }
    return ['-s', serial];
  }

  function stop() {
    liveRequest++;
    const current = stream;
    stream = undefined;
    current?.child.kill();
  }

  async function check(serial) {
    const out = await runAdb([...target(serial), 'shell',
      `test -x ${DIR}/ghostgates && echo ghostgates; test -x ${DIR}/g3cap && echo g3cap; test -x ${PC_CAPTURE} && echo g3cap-pc; pidof ghostgates >/dev/null && echo running; true`]);
    const flags = out.split(/\s+/);
    const pcInstalled = flags.includes('g3cap-pc');
    const pcAvailable = devices.get(serial)?.isGoggles3 && existsSync(LOCAL_CAPTURE);
    return {
      controls: flags.includes('ghostgates'),
      live: pcInstalled || pcAvailable || flags.includes('g3cap'),
      pcInstalled,
      needsSetup: pcAvailable && !pcInstalled,
      running: flags.includes('running'),
    };
  }

  async function installCapture(args) {
    const staging = `${PC_CAPTURE}.${randomUUID()}.upload`;
    await prepareGogglesDisplay((command, timeout) => runAdb([...args, ...command], timeout));
    await runAdb([...args, 'shell', 'mkdir', '-p', DIR]);
    try {
      await runAdb([...args, 'push', LOCAL_CAPTURE, staging]);
      await runAdb([...args, 'shell', `chmod 755 ${staging} && mv ${staging} ${PC_CAPTURE}`]);
    } catch (error) {
      await runAdb([...args, 'shell', 'rm', '-f', staging]).catch(() => {});
      throw error;
    }
  }

  async function waitForGoggles(seconds) {
    for (let i = 0; i < seconds; i++) {
      await new Promise(resolve => setTimeout(resolve, 1000));
      const output = await runAdb(['devices', '-l']).catch(() => '');
      const line = output.split('\n').find(entry => /e3t_zv902/.test(entry) && /\sdevice\s/.test(entry));
      if (line) return line.trim().split(/\s+/)[0];
    }
    return null;
  }

  /** a line in goggles.log; the console too */
  function logTo(logPath) {
    mkdirSync(dirname(logPath), { recursive: true });
    return line => {
      console.log('[goggles]', line);
      appendFileSync(logPath, `${new Date().toISOString()} ${line}\n`);
    };
  }

  /** adb for the goggles that are plugged in and rooted */
  async function connected() {
    const found = (await list()).find(device => device.isGoggles3 && device.state === 'device');
    if (!found) throw new Error('No goggles connected.');
    return (args, timeout) => runAdb(['-s', found.serial, ...args], timeout);
  }

  async function enableAdb(logPath) {
    const log = logTo(logPath);
    log('enable ADB requested');
    if (process.platform === 'win32') {
      const driver = await dumlInterfaceDriver().catch(() => null);
      log(`DUML interface driver: ${driver ?? 'not found'}`);
      if (driver && driver !== 'WinUSB') await installWinUsb(logPath);
    }
    await sendRoot(log);
    const serial = await waitForGoggles(20);
    if (!serial) throw new Error('The root command was sent, but ADB did not see the goggles within 20 seconds. Reconnect the goggles and try again.');
    log(`root ADB connected: ${serial}`);
    const shell = command => runAdb(['-s', serial, 'shell', command]);
    const permissive = await selinuxPermissive(shell, log).catch(error => { log(`SELinux step failed: ${error.message}`); return false; });
    return permissive ? 'ADB enabled. Goggles connected with root.'
      : 'ADB enabled, but SELinux is still enforcing on this firmware. Streaming may not start.';
  }

  async function list() {
    const output = await runAdb(['devices', '-l']);
    devices = new Map();
    for (const line of output.split('\n').slice(1)) {
      const [serial, state, ...info] = line.trim().split(/\s+/);
      if (!/^[A-Za-z0-9][A-Za-z0-9._:%-]{0,255}$/.test(serial) || !state) continue;
      const model = info.find(field => field.startsWith('model:'))?.slice(6).replaceAll('_', ' ');
      const isGoggles3 = info.some(field => field === 'product:e3t_zv902' || field === 'device:e3t_zv902')
        || /goggles\s*3/i.test(model ?? '');
      const label = isGoggles3 ? 'DJI Goggles 3' : model || serial;
      devices.set(serial, { serial, state, label, isGoggles3 });
    }
    return [...devices.values()];
  }

  return {
    usbStatus,
    enableAdb,
    list,
    /** what AR is doing there: idle, starting, running, stopping, or failed (once) and why */
    async arState(logPath) {
      const adbFor = await connected(), state = await readArState(adbFor, ar);
      return { state, why: state === 'failed' ? await whyFailed(adbFor, logTo(logPath)) : '' };
    },
    /** GhostGates and the courses to the goggles. While AR is up it stays as it is, and takes over the course it has laid out. */
    async sync(courses, logPath) {
      const log = logTo(logPath), adbFor = await connected();
      const off = ['idle', 'failed'].includes(await readArState(adbFor, ar));
      log(`sync: ${Array.isArray(courses) ? courses.length : 0} courses, AR ${off ? 'off' : 'on'}`);
      try {
        if (off) await deploy(adbFor, LOCAL_AR, log, DIR, coreRelease(LOCAL_AR, coreVersion));
        const result = await sendCourses(adbFor, courses, log);
        if (!off) await adbFor(['shell', `${DIR}/ghostgates cmd refresh`], 15_000).catch(error => log(`course update: ${error.message}`));
        return result;
      } catch (error) { log(`sync failed: ${error.message}`); throw error; }
    },
    async startAr(logPath) {
      const log = logTo(logPath);
      log('Start AR');
      try { await startAr(await connected(), ar, log); }
      catch (error) { log(`AR did not start: ${error.message}`); throw error; }
    },
    updatesAvailable() {
      return Boolean(coreRelease(LOCAL_AR, coreVersion)?.signed);
    },
    async softwareUpdates(logPath) {
      const log = logTo(logPath);
      const release = coreRelease(LOCAL_AR, coreVersion);
      if (!release?.signed) throw new Error('Software Updates needs a signed Core release.');
      log('Software Updates');
      try { await softwareUpdates(await connected(), ar, LOCAL_AR, release, log); }
      catch (error) { log(`Software Updates failed: ${error.message}`); throw error; }
    },
    check,
    command(serial, action, mode) {
      const args = action === 'setMode' && typeof mode === 'string' && MODE.test(mode) ? ['mode', mode] : COMMANDS.get(action);
      if (!args) throw new Error('Unknown goggles command.');
      return runAdb([...target(serial), 'shell', `${DIR}/ghostgates`, 'cmd', ...args]);
    },
    async start(serial) {
      const args = target(serial);
      stop();
      const request = liveRequest;
      const capability = await check(serial);
      if (!capability.live) throw new Error('Build the PC capture helper with npm run setup:goggles.');
      if (capability.needsSetup) await installCapture(args);
      if (request !== liveRequest) return;
      const useLocalBuffers = capability.pcInstalled || capability.needsSetup;
      const captureArgs = useLocalBuffers ? [PC_CAPTURE, '5', '70', '1', 'pc'] : [`${DIR}/g3cap`, '15', '70', '1'];
      // Windows ADB's shell output translates newlines even with -T. exec-out preserves JPEG bytes.
      const child = spawn(adb, [...args, 'exec-out', ...captureArgs],
        { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
      const reader = createFrameReader();
      const current = { child, reader, message: '', ended: false };
      stream = current;
      child.stdout.on('data', chunk => reader.feed(chunk));
      child.stderr.on('data', chunk => { current.message = (current.message + chunk).slice(-500); });
      child.on('error', error => {
        current.message = error.code === 'ENOENT' ? 'ADB was not found.' : 'Could not start g3cap.';
        current.ended = true;
      });
      child.on('close', code => {
        current.ended = true;
        current.message = current.message.trim() || reader.diagnostic() || `Live view ended${code ? ` (exit ${code})` : ''}.`;
      });
    },
    latest(after) {
      return stream ? {
        frame: stream.reader.latest(after), ended: stream.ended, message: stream.message || stream.reader.diagnostic(),
      } : { frame: null, ended: true, message: 'Live view stopped.' };
    },
    stop,
  };
}
