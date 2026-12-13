import type { SharedCourses } from './phone-share';
type Device = { serial: string; label: string; state: string; isGoggles3?: boolean };
type GogglesUsbStatus = { present: boolean; adbInterface: boolean | null };
type DeviceStatus = { controls: boolean; live: boolean; needsSetup: boolean; running: boolean };
type Display = { id: number; label: string; current: boolean };
type LiveState = {
  frame: { sequence: number; data: Uint8Array } | null;
  ended: boolean;
  message: string;
};
export type TrackShareInfo = { port: number; addresses: string[]; listening: boolean; error: string | null };
export type ControllerSample = { id: string; axes: number[]; buttons: boolean[]; rightPad: [number, number] | null };

interface DesktopBridge {
  controllerStatus(): Promise<string | null>;
  onControllerSample(callback: (sample: ControllerSample | null) => void): void;
  onControllerStatus(callback: (error: string | null) => void): void;
  listDevices(): Promise<Device[]>;
  gogglesUsbStatus?(): Promise<GogglesUsbStatus | null>;
  enableGogglesAdb?(): Promise<string>;
  checkDevice(serial: string): Promise<DeviceStatus>;
  sendCommand(serial: string, action: string, mode: string): Promise<string>;
  startLive(serial: string): Promise<void>;
  latestLive(after: number): Promise<LiveState>;
  stopLive(): Promise<void>;
  listDisplays(): Promise<Display[]>;
  openDisplay(id: number): Promise<void>;
  closeDisplay(): Promise<void>;
  onDisplayClosed(callback: () => void): void;
  streamConnect(serial?: string): Promise<void>;
  streamSend(data: Uint8Array): Promise<void>;
  streamDisconnect(): Promise<void>;
  /** adds a line to the main process's g3display.log */
  streamLog?(line: string): Promise<void>;
  onStreamData(callback: (data: Uint8Array) => void): void;
  onStreamClosed(callback: () => void): void;
  /** a phone can sync with these courses from now on, until closeTrackShare */
  openTrackShare?(shared: SharedCourses): Promise<TrackShareInfo>;
  /** the courses changed while the screen is open */
  updateTrackShare?(shared: SharedCourses): Promise<void>;
  closeTrackShare?(): Promise<void>;
  /** what is newer on the phone: the text for readPhoneChanges */
  onPhoneChanges?(callback: (text: string) => void): void;
  onTrackServed?(callback: (served: { address: string; name: string; at: number }) => void): void;
  /** an add-on's own channels (electron/addons/, the full version), "addon:" before the name */
  addonInvoke?(channel: string, ...args: unknown[]): Promise<unknown>;
  onAddon?(channel: string, callback: (data: unknown) => void): void;
  /** null where the source has no imagery at that zoom */
  mapTile?(source: string, z: number, x: number, y: number): Promise<Uint8Array | null>;
  mapSearch?(query: string): Promise<{ name: string; lat: number; lon: number }[]>;
}

declare global {
  interface Window { ghostgatesDesktop?: DesktopBridge }
}

function element<T extends HTMLElement>(id: string) {
  return document.getElementById(id) as T;
}

function errorMessage(error: unknown) {
  return error instanceof Error ? error.message.replace(/^Error invoking remote method '[^']+': Error: /, '') : String(error);
}

import { DisplaySession, type HeadPose } from './g3display/session';

export function setupDesktopTools(useFpvCamera: () => void, onViewChange: () => void) {
  const native = window.ghostgatesDesktop;
  const live = element('live-view');
  const liveImage = element<HTMLImageElement>('live-image');
  const liveStatus = element('live-status');
  const displayStatus = element('pc-display-status');
  const monitorStatus = element('monitor-status');
  const displayStart = element<HTMLButtonElement>('pc-display-start');
  const displayExit = element<HTMLButtonElement>('pc-display-exit');
  const displayList = element<HTMLSelectElement>('pc-display-monitor');
  const viewport = element('viewport');
  const mode = element<HTMLSelectElement>('goggles-mode');
  const status = element('goggles-status');
  const liveButton = element<HTMLButtonElement>('goggles-live');
  const streamButton = element<HTMLButtonElement>('stream-button');
  const commandButtons = [...document.querySelectorAll<HTMLButtonElement>('[data-goggles-action]')];
  let capability: DeviceStatus | undefined;
  let busy = false;
  let frameUrl: string | undefined;
  let liveGeneration = 0;
  let displayActive = false;
  let streamSession: DisplaySession | null = null;
  let headPose: HeadPose | null = null;
  let streamConnected = false;
  let streamBusy = false;
  let scanTimer: ReturnType<typeof setInterval> | undefined;
  let scanning = false;
  // only one headset is ever connected, so we track it directly instead of a picker
  let gogglesSerial = '';
  /** 'none' = not detected, 'usb' = plugged in but still in stock USB mode, 'ready' = root ADB connected */
  let gogglesState: 'none' | 'usb' | 'ready' = 'none';
  let checkedSerial = '';

  function updateControls() {
    const liveOpen = !live.hidden;
    const streaming = Boolean(streamSession?.isStreaming);
    liveButton.disabled = busy || liveOpen || streamBusy || streaming || !capability?.live;
    streamButton.disabled = !native || busy || liveOpen || streamBusy || gogglesState === 'none';
    displayStart.disabled = liveOpen || Boolean(native && !displayList.value);
    for (const button of commandButtons) button.disabled = busy || !capability?.controls || !capability.running;
  }

  async function whileBusy(action: () => Promise<void>) {
    if (busy) return;
    busy = true;
    updateControls();
    try { await action(); }
    catch (error) { status.textContent = errorMessage(error); }
    finally { busy = false; updateControls(); }
  }

  async function checkDevice() {
    capability = undefined;
    checkedSerial = '';
    if (!native || !gogglesSerial) return;
    const serial = gogglesSerial;
    const result = await native.checkDevice(serial);
    if (gogglesSerial !== serial) return;
    capability = result;
    checkedSerial = serial;
    // only streaming is shown for now (live view and run controls are set aside)
    status.textContent = 'Goggles connected.';
  }

  async function scanDevices(manual = false) {
    if (!native || scanning || busy || !live.hidden || streamBusy || streamSession?.isStreaming) return;
    scanning = true;
    updateControls();
    try {
      const all = await native.listDevices().catch(() => [] as Device[]);
      const goggles = all.filter(entry => entry.isGoggles3 || /goggles\s*3/i.test(entry.label));
      const authorized = goggles.find(entry => entry.state === 'device');
      const usb = authorized ? null : await native.gogglesUsbStatus?.().catch(() => null);
      if (busy || !live.hidden || streamBusy || streamSession?.isStreaming) return;

      if (authorized) {
        gogglesSerial = authorized.serial;
        gogglesState = 'ready';
        if (manual || checkedSerial !== gogglesSerial) await checkDevice();
        else if (!capability) status.textContent = 'Goggles connected.';
        return;
      }

      gogglesSerial = '';
      checkedSerial = '';
      capability = undefined;
      if (usb?.present || goggles.length) {
        // plugged in (stock USB mode or still authorizing) — pressing Stream handles the rest
        gogglesState = 'usb';
        status.textContent = 'Goggles connected.';
      } else {
        gogglesState = 'none';
        status.textContent = 'No goggles connected.';
      }
    } catch (error) {
      if (manual || gogglesState === 'none') status.textContent = errorMessage(error);
    } finally {
      scanning = false;
      updateControls();
    }
  }

  if (native) {
    element('goggles-browser-note').hidden = true;
    for (const id of ['goggles-tools', 'goggles-video-in', 'goggles-video-out', 'goggles-run-tools']) {
      element(id).hidden = false;
    }
    for (const button of commandButtons) button.addEventListener('click', () => void whileBusy(async () => {
      status.textContent = await native.sendCommand(gogglesSerial, button.dataset.gogglesAction!, mode.value);
    }));
    liveButton.addEventListener('click', () => void whileBusy(async () => {
      if (capability?.needsSetup) status.textContent = 'Installing the PC capture helper…';
      await native.startLive(gogglesSerial);
      if (capability?.needsSetup) {
        capability.needsSetup = false;
        status.textContent = capability.running ? 'GhostGates is running on the selected device.' : 'PC capture helper installed.';
      }
      if (document.pointerLockElement) document.exitPointerLock();
      live.hidden = false;
      onViewChange();
      liveStatus.textContent = 'Waiting for a frame…';
      void pollLive(++liveGeneration, 0, performance.now());
    }));

    const displayField = element('pc-display-field');
    displayField.hidden = false;
    displayField.closest('details')?.addEventListener('toggle', async event => {
      if (!(event.currentTarget as HTMLDetailsElement).open) return;
      try {
        monitorStatus.textContent = '';
        const selected = displayList.value;
        const displays = await native.listDisplays();
        displayList.replaceChildren(...displays.map(display => new Option(display.label, String(display.id))));
        const choice = displays.find(display => String(display.id) === selected) ?? displays.find(display => display.current);
        if (choice) displayList.value = String(choice.id);
      } catch (error) { monitorStatus.textContent = errorMessage(error); }
      finally { updateControls(); }
    });
    native.onDisplayClosed(resetDisplay);

    // ---- goggles display streaming ----
    const streamTools = element('stream-tools');
    const headtrackInput = element<HTMLInputElement>('stream-headtrack');
    const recenterButton = element<HTMLButtonElement>('stream-recenter');
    streamTools.hidden = false;

    function streamUpdateControls() {
      headtrackInput.disabled = !streamConnected;
      recenterButton.disabled = !streamConnected || !headtrackInput.checked;
      streamButton.textContent = streamSession?.isStreaming ? 'Stop stream' : 'Stream to goggles';
      updateControls();
      onViewChange();
    }

    /** console + g3display.log; a line repeated back to back (a failing frame send) is written once */
    let lastStreamLog = '';
    function streamLog(line: string) {
      if (line === lastStreamLog) return;
      lastStreamLog = line;
      console.log('[stream]', line);
      void native!.streamLog?.(line).catch(() => {});
    }

    async function streamConnect() {
      displayStatus.textContent = 'Connecting to goggles…';
      streamLog(`connect ${gogglesSerial || '(auto)'}`);
      const session = new DisplaySession(data => {
        void native!.streamSend(data).catch(error => {
          if (streamSession === session && streamConnected) {
            displayStatus.textContent = errorMessage(error);
            streamLog(`send failed: ${errorMessage(error)}`);
          }
        });
      });
      streamSession = session;
      session.onStatus = msg => { displayStatus.textContent = msg; streamLog(`status: ${msg}`); };
      session.onLog = line => streamLog(line);
      session.onPose = pose => { headPose = pose; };
      session.onInfo = () => { streamUpdateControls(); };
      try {
        await native!.streamConnect(gogglesSerial || undefined);
        streamConnected = streamSession === session;
      } catch (error) {
        if (streamSession === session) streamSession = null;
        displayStatus.textContent = errorMessage(error);
        streamLog(`connect failed: ${errorMessage(error)}`);
        // put the goggles back the way they were (restarts the DJI UI if it was stopped)
        void native!.streamDisconnect().catch(() => {});
      }
    }

    /** close the link and give the goggles back their own UI */
    async function streamStop(message: string) {
      streamLog(`stop: ${message}`);
      streamSession?.stopStreaming();
      streamDisconnect();
      displayStatus.textContent = 'Stopping…';
      try {
        await native!.streamDisconnect();
        displayStatus.textContent = message;
      } catch (error) {
        displayStatus.textContent = errorMessage(error);
        streamLog(`disconnect failed: ${errorMessage(error)}`);
      }
      streamUpdateControls();
    }

    function streamDisconnect() {
      streamSession?.dispose();
      streamSession = null;
      streamConnected = false;
      headPose = null;
      headtrackInput.checked = false;
      streamUpdateControls();
    }

    native.onStreamData(chunk => streamSession?.feed(chunk));
    native.onStreamClosed(() => {
      void streamStop('Goggles disconnected.');
    });

    streamButton.addEventListener('click', async () => {
      if (streamBusy || !live.hidden || gogglesState === 'none') return;
      if (streamSession?.isStreaming) {
        streamBusy = true;
        updateControls();
        try {
          await streamStop('Stream stopped. The goggles are back to normal.');
        } finally {
          streamBusy = false;
          streamUpdateControls();
        }
        return;
      }
      streamBusy = true;
      updateControls();
      try {
        // stock USB mode → switch the headset to root ADB first, automatically (one UAC prompt)
        if (gogglesState !== 'ready') {
          if (!native.enableGogglesAdb) { displayStatus.textContent = 'Streaming is not available in this build.'; return; }
          displayStatus.textContent = 'Starting… approve the Windows prompt if one appears.';
          streamLog('auto-enabling ADB before streaming');
          try {
            await native.enableGogglesAdb();
            gogglesState = 'ready';
          } catch (error) {
            displayStatus.textContent = errorMessage(error);
            streamLog(`enable adb failed: ${errorMessage(error)}`);
            return;
          }
        }
        if (!streamConnected) {
          await streamConnect();
          if (!streamConnected) return;
        }
        if (!streamSession?.isConfigured) displayStatus.textContent = 'Waiting for the goggles display receiver…';
        const deadline = performance.now() + 10_000;
        while (streamSession && !streamSession.isConfigured && performance.now() < deadline) {
          await new Promise(resolve => setTimeout(resolve, 100));
        }
        if (!streamSession?.isConfigured) {
          if (streamSession) await streamStop('The goggles display receiver did not respond.');
          return;
        }
        useFpvCamera();
        streamSession.startStreaming(30);
        streamLog('streaming at up to 30 fps');
      } finally {
        streamBusy = false;
        streamUpdateControls();
      }
    });
    element('stream-indicator').addEventListener('click', () => streamButton.click());

    headtrackInput.addEventListener('change', () => {
      if (streamSession) {
        streamSession.setHeadTracking(headtrackInput.checked);
        if (!headtrackInput.checked) headPose = null;
      }
      streamUpdateControls();
    });

    recenterButton.addEventListener('click', () => {
      streamSession?.recenter();
      headPose = null;
    });
  }

  async function pollLive(generation: number, after: number, started: number) {
    if (!native) return;
    try {
      const { frame, ended, message } = await native.latestLive(after);
      if (generation !== liveGeneration) return;
      if (frame) {
        if (frameUrl) URL.revokeObjectURL(frameUrl);
        frameUrl = URL.createObjectURL(new Blob([new Uint8Array(frame.data)], { type: 'image/jpeg' }));
        liveImage.src = frameUrl;
        liveImage.hidden = false;
        liveStatus.textContent = 'Goggles live view';
        after = frame.sequence;
        started = performance.now();
      }
      if (!after && message.trim()) liveStatus.textContent = message.trim();
      if (ended || performance.now() - started > 10_000) {
        liveStatus.textContent = message.trim() || 'No frames received from g3cap.';
        await native.stopLive();
        return;
      }
      setTimeout(() => {
        if (generation === liveGeneration) void pollLive(generation, after, started);
      }, 70);
    } catch (error) {
      if (generation === liveGeneration) liveStatus.textContent = errorMessage(error);
    }
  }

  async function closeLive() {
    ++liveGeneration;
    if (frameUrl) URL.revokeObjectURL(frameUrl);
    frameUrl = undefined;
    liveImage.removeAttribute('src');
    liveImage.hidden = true;
    live.hidden = true;
    onViewChange();
    try { await native?.stopLive(); }
    catch (error) { status.textContent = errorMessage(error); }
    finally { updateControls(); }
  }

  function resetDisplay() {
    displayActive = false;
    displayExit.hidden = true;
    document.body.classList.remove('pc-display');
  }

  displayStart.addEventListener('click', async () => {
    if (displayActive || !live.hidden || (native && !displayList.value)) return;
    displayStart.disabled = true;
    monitorStatus.textContent = '';
    try {
      if (native) await native.openDisplay(Number(displayList.value));
      else await viewport.requestFullscreen();
      useFpvCamera();
      displayActive = true;
      displayExit.hidden = false;
      document.body.classList.add('pc-display');
      displayStart.blur();
    } catch (error) { monitorStatus.textContent = errorMessage(error); }
    finally { updateControls(); }
  });

  async function closeDisplay() {
    try {
      if (document.pointerLockElement) document.exitPointerLock();
      if (native) await native.closeDisplay();
      else if (document.fullscreenElement) await document.exitFullscreen();
      resetDisplay();
    } catch (error) { monitorStatus.textContent = errorMessage(error); }
  }

  element('live-close').addEventListener('click', () => void closeLive());
  displayExit.addEventListener('click', () => void closeDisplay());
  document.addEventListener('fullscreenchange', () => {
    if (!native && !document.fullscreenElement) resetDisplay();
  });
  updateControls();
  return {
    setGogglesPanelActive(active: boolean) {
      clearInterval(scanTimer);
      if (!native || !active) return;
      void scanDevices(true);
      scanTimer = setInterval(() => void scanDevices(), 2500);
    },
    liveOpen: () => !live.hidden, closeLive, displayOpen: () => displayActive, closeDisplay,
    streamSession: () => streamSession,
    headPose: () => headPose,
    clearHeadPose: () => { headPose = null; },
  };
}
