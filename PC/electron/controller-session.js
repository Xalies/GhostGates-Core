import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { createSteamController } from './steam-controller.js';

const runFile = promisify(execFile);
const SAMPLE_INTERVAL = 8;
const OWNER_INTERVAL = 2000;
const RELEASE_DELAY = 200;

async function controllerOwner() {
  try {
    const { stdout } = await runFile('tasklist.exe', ['/FO', 'CSV', '/NH'], { windowsHide: true, timeout: 3000 });
    if (/^"steam[.]exe",/im.test(stdout)) return 'Steam Input';
    if (/^"SteamControllerBridge(?:-Escalation)?[.]exe",/im.test(stdout)) return 'Steam Controller Mapper';
  } catch {
    // Direct HID remains available if Windows cannot enumerate the running apps.
  }
  return null;
}

function changed(previous, current) {
  if (!previous || !current) return previous !== current;
  const moved = (axes, last) => axes.some((value, index) => Math.abs(value - last[index]) >= 0.002 || (value === 0 && last[index] !== 0));
  if (moved(current.axes, previous.axes) || current.buttons.some((down, index) => down !== previous.buttons[index])) return true;
  if (!current.rightPad || !previous.rightPad) return Boolean(current.rightPad) !== Boolean(previous.rightPad);
  return moved(current.rightPad, previous.rightPad);
}

export function createControllerSession(webContents) {
  let native;
  let samples;
  let owners;
  let release;
  let previous = null;
  let notice = null;
  let focused = false;
  let generation = 0;
  let pendingOwnerCheck = false;

  function send(channel, value) {
    if (!webContents.isDestroyed() && !webContents.isLoading()) webContents.send(channel, value);
  }

  function setNotice(value) {
    if (value === notice) return;
    notice = value;
    send('controller:status', notice);
  }

  function closeNative() {
    clearInterval(samples);
    samples = undefined;
    native?.dispose();
    native = undefined;
    previous = null;
  }

  async function reconcile() {
    if (pendingOwnerCheck) return;
    pendingOwnerCheck = true;
    const request = generation;
    const owner = await controllerOwner();
    pendingOwnerCheck = false;
    if (!focused) return;
    if (request !== generation) { void reconcile(); return; }
    if (owner) {
      if (native) {
        closeNative();
        send('controller:sample', null);
      }
      setNotice(`Waiting for a standard gamepad from ${owner}.`);
      return;
    }
    if (native) return;
    try {
      native = createSteamController();
      setNotice(null);
    } catch (error) {
      setNotice(error.message);
      return;
    }
    if (!native) return;
    samples = setInterval(() => {
      if (!focused || webContents.isLoading()) return;
      const sample = native.sample(Date.now());
      if (changed(previous, sample)) {
        previous = sample;
        send('controller:sample', sample);
      }
    }, SAMPLE_INTERVAL);
  }

  return {
    setFocused(value) {
      if (process.platform !== 'win32' || value === focused) return;
      focused = value;
      generation++;
      clearInterval(owners);
      clearTimeout(release);
      previous = null;
      if (focused) {
        void reconcile();
        owners = setInterval(() => void reconcile(), OWNER_INTERVAL);
      } else {
        send('controller:sample', null);
        release = setTimeout(closeNative, RELEASE_DELAY);
      }
    },
    resync() {
      send('controller:sample', focused ? previous : null);
      send('controller:status', notice);
    },
    status: () => notice,
    dispose() {
      focused = false;
      generation++;
      clearInterval(owners);
      clearTimeout(release);
      closeNative();
    },
  };
}
