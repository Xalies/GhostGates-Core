import type { SharedCourse } from './phone-share';

const problemText = (error: unknown) => (error instanceof Error ? error.message : String(error)).replace(/^Error invoking remote method '[^']+': (Error: )?/, '');

/** Sync goggles sends GhostGates and the courses. Start AR syncs them before starting the overlay. */
export function setupGogglesSync(courses: () => SharedCourse[]) {
  const native = window.ghostgatesDesktop;
  const section = document.getElementById('goggles-sync')!;
  const card = document.getElementById('goggles-card')!;
  const state = document.getElementById('goggles-state')!;
  const detail = document.getElementById('goggles-detail')!;
  const syncButton = document.getElementById('btn-goggles-sync') as HTMLButtonElement;
  const startButton = document.getElementById('btn-goggles-start') as HTMLButtonElement;
  const updatesButton = document.getElementById('btn-goggles-updates') as HTMLButtonElement;
  if (!native?.syncGoggles) return { open() {}, close() {} };
  section.hidden = false;

  let found: 'none' | 'usb' | 'ready' = 'none';
  let ar: 'idle' | 'starting' | 'running' | 'stopping' = 'idle';
  let busy = '';                    // what it is doing now
  let problem = '';
  let synced = '';                  // what the last sync did, until the goggles are unplugged
  let updatesReady = false;
  let looking = false;
  let timer: ReturnType<typeof setInterval> | undefined;

  function show() {
    const [kind, title, text] = busy ? ['ready', busy, found === 'ready' ? 'Leave the cable in.' : 'Leave the cable in. Approve the Windows prompt if one appears.']
      : problem ? ['off', 'That didn\'t work', problem]
      : found === 'none' ? ['off', 'No goggles connected', 'Turn them on and plug them into this PC.']
      : ar === 'starting' ? ['ready', 'AR is starting', 'About 30 seconds: 10 beeps, then the picture goes black for a moment. Leave the cable in.']
      : ar === 'running' ? ['sent', 'AR is on', `${synced ? `${synced} ` : ''}You can unplug the goggles. QUIT AR in their menu ends it.`]
      : ar === 'stopping' ? ['ready', 'AR is stopping', '']
      : updatesReady ? ['sent', 'Software Updates ready', 'In the goggles, open More → Wi-Fi to set up a network, then More → Software Updates. Close the panel before starting AR.']
      : found === 'usb' && !updatesButton.hidden ? ['ready', 'Goggles connected', 'Sync goggles to enable Software Updates.']
      : synced ? ['sent', 'Goggles synced', synced]
      : ['ready', 'Goggles connected', 'Ready to sync'];
    card.dataset.state = kind;
    if (state.textContent !== title) state.textContent = title;
    if (detail.textContent !== text) detail.textContent = text;
    syncButton.disabled = Boolean(busy) || found === 'none' || ar === 'starting' || ar === 'stopping';
    startButton.disabled = syncButton.disabled || ar === 'running';
    updatesButton.disabled = startButton.disabled || found !== 'ready';
  }

  async function look() {
    if (looking || busy) return;
    looking = true;
    try {
      const all = await native!.listDevices().catch(() => []);
      const ready = all.some(device => device.isGoggles3 && device.state === 'device');
      const now = ready ? 'ready' : (await native!.gogglesUsbStatus?.().catch(() => null))?.present ? 'usb' : 'none';
      const there = ready ? await native!.gogglesArState!() : null;
      if (busy) return;
      if (now !== found) problem = '';
      if (now === 'none') synced = '';
      found = now;
      ar = !there || there.state === 'failed' ? 'idle' : there.state;
      if (found !== 'ready' || ar !== 'idle') updatesReady = false;
      if (there?.state === 'failed') problem = `AR did not start. ${there.why || 'Unplug the goggles, turn them off and on, and try again.'}`;
    } catch { /* unplugged in between: the next look finds out */ }
    finally { looking = false; show(); }
  }

  async function sync() {
    if (found !== 'ready') {
      busy = 'Connecting to the goggles…';
      show();
      await native!.enableGogglesAdb!();
      found = 'ready';
    }
    busy = 'Syncing the goggles…';
    show();
    const all = courses().filter(course => course.gates);
    const result = await native!.syncGoggles!(all);
    const sent = result.sent === 1 ? '1 course' : `${result.sent} courses`;
    const at = new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
    synced = `Sent ${sent} at ${at}.`;
    if (result.tooMany) synced += ` The goggles have ${result.total} courses and their menu shows ${result.tooMany}: delete some.`;
  }

  async function run(action: () => Promise<void>) {
    if (busy) return;
    busy = 'Looking at the goggles…';
    updatesReady = false;
    problem = '';
    show();
    try { await action(); } catch (error) { problem = problemText(error); }
    busy = '';
    show();
    void look();
  }
  syncButton.addEventListener('click', () => void run(sync));
  if (native.hasCoreUpdates && native.openCoreUpdates) {
    void native.hasCoreUpdates().then(available => {
      updatesButton.hidden = !available;
      show();
    }).catch(() => { updatesButton.hidden = true; });
    updatesButton.addEventListener('click', () => void run(async () => {
      busy = 'Preparing Software Updates…';
      show();
      await native.openCoreUpdates!();
      updatesReady = true;
    }));
  }
  startButton.addEventListener('click', () => void run(async () => {
    await sync();
    busy = 'Starting AR…';
    show();
    await native.startGogglesAr!();
    ar = 'starting';
  }));

  return {
    open() {
      clearInterval(timer);
      show();
      void look();
      timer = setInterval(() => void look(), 2500);
    },
    close() { clearInterval(timer); },
  };
}
