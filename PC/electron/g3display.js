// g3display transport: pushes the display receiver to the goggles,
// starts it via ADB, and connects over TCP.

import { createConnection } from 'node:net';
import { execFile } from 'node:child_process';
import { appendFileSync, existsSync, mkdirSync, renameSync, statSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const runFile = promisify(execFile);
const G3D_PORT = 43210;
const DEVICE_DIR = '/data/local/tmp/ghostgates';
const DEVICE_BIN = `${DEVICE_DIR}/g3display`;

const exe = process.platform === 'win32' ? 'adb.exe' : 'adb';
const sdk = [process.env.ANDROID_HOME, process.env.ANDROID_SDK_ROOT,
  process.env.LOCALAPPDATA && join(process.env.LOCALAPPDATA, 'Android', 'Sdk')];
const adb = process.env.GHOSTGATES_ADB || sdk.filter(Boolean).map(dir => join(dir, 'platform-tools', exe)).find(existsSync) || exe;

// The built g3display binary lives in the Goggles folder's out (from source), or in the installed app's
// resources/goggles (electron-builder.yml)
function findLocalBinary() {
  // dev: GhostGates/Goggles/out, reached from GhostGates/PC/electron (../../Goggles/out)
  const here = dirname(fileURLToPath(import.meta.url));
  const paths = [
    join(here, '..', '..', 'Goggles', 'out', 'g3display'),
    ...(process.resourcesPath ? [join(process.resourcesPath, 'goggles', 'g3display')] : []),
    join(here, '..', 'g3display'),
  ];
  return paths.find(existsSync) || null;
}

// every line also goes to <logs>/g3display.log (set by createG3display), so a failed stream
// on someone's PC leaves a record; past 1 MB the file moves to g3display.old.log
let logFile = null;
function log(...args) {
  console.log('[g3display]', ...args);
  if (!logFile) return;
  const text = args.map(a => (typeof a === 'string' ? a : a instanceof Error ? a.message : JSON.stringify(a))).join(' ');
  try { appendFileSync(logFile, `${new Date().toISOString()} ${text}\n`); } catch { /* logging must never break streaming */ }
}
function openLog(path) {
  try {
    mkdirSync(dirname(path), { recursive: true });
    if (existsSync(path) && statSync(path).size > 1024 * 1024) renameSync(path, path.replace(/\.log$/, '.old.log'));
    logFile = path;
  } catch (error) {
    console.log('[g3display] cannot write log file', path, error);
  }
}

async function runAdb(args) {
  log('adb', ...args);
  try {
    const { stdout, stderr } = await runFile(adb, args, { timeout: 15000, windowsHide: true, maxBuffer: 256 * 1024 });
    if (stderr?.trim()) log('  stderr:', stderr.trim());
    return stdout.trim();
  } catch (error) {
    if (error.code === 'ENOENT') throw new Error('ADB was not found. Install Android Platform Tools or set GHOSTGATES_ADB.');
    if (error.killed) throw new Error('ADB timed out.');
    const msg = (error.stderr || error.stdout || 'ADB command failed.').trim().slice(0, 500);
    log('  error:', msg);
    throw new Error(msg);
  }
}

/** @param {{ logPath?: string }} [options] logPath: file that gets every log line */
export function createG3display({ logPath } = {}) {
  if (logPath) openLog(logPath);
  let socket = null;
  let connectedSerial = null;
  let onData = null;
  let onClose = null;

  async function pushBinary(serial) {
    const local = findLocalBinary();
    if (!local) throw new Error('g3display binary not found. Run Goggles\\build.ps1 first.');
    const args = ['-s', serial];
    await runAdb([...args, 'shell', `mkdir -p ${DEVICE_DIR}`]);
    await runAdb([...args, 'push', local, DEVICE_BIN]);
    await runAdb([...args, 'shell', `chmod 755 ${DEVICE_BIN}`]);
  }

  async function connect(serial) {
    if (socket) throw new Error('Already connected.');
    log('connect', serial);
    const args = ['-s', serial];
    connectedSerial = serial;

    // Check if g3display is already on the device; push if not or if local is newer
    try {
      const result = await runAdb([...args, 'shell', `test -x ${DEVICE_BIN} && echo found`]);
      if (result !== 'found') await pushBinary(serial);
    } catch {
      await pushBinary(serial);
    }

    // Kill any previous instance
    await runAdb([...args, 'shell', 'killall g3display 2>/dev/null; true']).catch(() => {});

    // Stop dji_arhome to free plane 6
    await runAdb([...args, 'shell', 'setprop ctl.stop dji_arhome 2>/dev/null; true']).catch(() => {});
    await new Promise(r => setTimeout(r, 300));

    // Start g3display with logging
    log('starting g3display on device');
    const startCmd = `nohup ${DEVICE_BIN} -1 > ${DEVICE_DIR}/g3display.log 2>&1 &`;
    await runAdb([...args, 'shell', startCmd]);

    // Give it a moment to bind, then verify
    await new Promise(r => setTimeout(r, 800));
    const procCheck = await runAdb([...args, 'shell', 'ps -A | grep g3display || echo NOT_RUNNING']).catch(() => 'check failed');
    log('process check:', procCheck);
    if (procCheck.includes('NOT_RUNNING')) {
      const logOut = await runAdb([...args, 'shell', `cat ${DEVICE_DIR}/g3display.log 2>/dev/null`]).catch(() => '');
      throw new Error(`g3display failed to start: ${logOut || 'no log output'}`);
    }

    // Forward the TCP port
    await runAdb([...args, 'forward', `tcp:${G3D_PORT}`, `tcp:${G3D_PORT}`]);

    // Connect via TCP
    log('connecting TCP to 127.0.0.1:' + G3D_PORT);
    return new Promise((resolve, reject) => {
      const sock = createConnection({ host: '127.0.0.1', port: G3D_PORT }, () => {
        log('TCP connected');
        socket = sock;
        resolve();
      });
      sock.on('data', chunk => onData?.(new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength)));
      // a socket we closed ourselves (disconnect) is no longer `socket`, so it raises no 'closed'
      sock.on('close', () => {
        if (socket !== sock) return;
        log('TCP closed by the goggles');
        socket = null;
        onClose?.();
      });
      sock.on('error', err => {
        if (!socket) reject(new Error(`Could not connect to g3display: ${err.message}`));
        else if (socket === sock) { log('TCP error:', err.message); socket = null; onClose?.(); }
      });
      setTimeout(() => { if (!socket) { sock.destroy(); reject(new Error('g3display connection timed out.')); } }, 5000);
    });
  }

  function send(data) {
    if (!socket || socket.destroyed) return;
    socket.write(Buffer.from(data));
  }

  /** stop streaming and hand the goggles back to the DJI UI: close TCP, remove the forward,
   *  stop g3display and restart dji_arhome. Every step is logged. */
  async function disconnect() {
    if (!connectedSerial) { log('disconnect: nothing connected'); return; }
    const serial = connectedSerial;
    connectedSerial = null;
    log('disconnect', serial);
    const sock = socket;
    socket = null;
    if (sock) { sock.destroy(); log('TCP closed'); }
    // with the phone also on adb, every call must name the goggles
    const args = ['-s', serial];
    const step = async (what, adbArgs) => {
      try {
        const out = await runAdb([...args, ...adbArgs]);
        log(`${what}: ok${out ? ` (${out})` : ''}`);
      } catch (error) {
        log(`${what}: failed: ${error instanceof Error ? error.message : error}`);
      }
    };
    await step('remove forward', ['forward', '--remove', `tcp:${G3D_PORT}`]);
    await step('stop g3display', ['shell', 'killall g3display 2>/dev/null; true']);
    await step('start dji_arhome', ['shell', 'setprop ctl.start dji_arhome 2>/dev/null; true']);
    await new Promise(r => setTimeout(r, 500));
    await step('process check', ['shell', "ps -A | grep -E 'g3display|dji_arhome' || echo NONE"]);
  }

  return {
    connect,
    send,
    disconnect,
    /** a line from the app's side of the stream (status, receiver messages) */
    log(line) { log('[app]', String(line)); },
    /** true from connect until disconnect, including a connect that failed part way */
    isConnected() { return connectedSerial !== null; },
    setOnData(cb) { onData = cb; },
    setOnClose(cb) { onClose = cb; },
  };
}
