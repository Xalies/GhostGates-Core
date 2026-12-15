import { app, BrowserWindow, ipcMain, screen } from 'electron';
import { existsSync } from 'node:fs';
import { basename, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { createGoggles } from './goggles.js';
import { createG3display } from './g3display.js';
import { createTrackShare } from './track-share.js';
import { createMapTiles } from './map-tiles.js';

const core = app.isPackaged ? basename(process.execPath) === 'GhostGates-Core-PC.exe'
  : !existsSync(new URL('../src/addons/', import.meta.url));
const goggles = createGoggles(core ? app.getVersion() : null);
const mapTiles = createMapTiles({ cacheDir: join(app.getPath('userData'), 'map-tiles'), version: app.getVersion() });
const g3displayBridge = createG3display({ logPath: join(app.getPath('logs'), 'g3display.log') });
const trackShare = createTrackShare({
  logPath: join(app.getPath('logs'), 'phone.log'),
  onServed: served => { if (!window?.webContents?.isDestroyed()) window.webContents.send('track:served', served); },
  onPhoneChanges: text => { if (!window?.webContents?.isDestroyed()) window.webContents.send('track:phone-changes', text); },
});
const index = new URL('../dist/index.html', import.meta.url);
const devURL = !app.isPackaged && process.env.GHOSTGATES_DEV_URL && new URL(process.env.GHOSTGATES_DEV_URL);
if (devURL && (devURL.protocol !== 'http:' || !['127.0.0.1', 'localhost'].includes(devURL.hostname))) {
  throw new Error('The development renderer must use a local Vite server.');
}
const rendererURL = devURL?.href ?? index.href;
if (process.platform === 'win32') app.setAppUserModelId('com.xalies.ghostgates.pc');
let window;
let restoreWindow;

function handle(channel, callback) {
  ipcMain.handle(channel, (event, ...args) => {
    if (event.sender !== window?.webContents || event.senderFrame !== event.sender.mainFrame ||
        event.senderFrame.url !== rendererURL) throw new Error('Unknown renderer.');
    return callback(...args);
  });
}

handle('goggles:list', goggles.list);
handle('goggles:usb-status', goggles.usbStatus);
const gogglesLog = join(app.getPath('logs'), 'goggles.log');
handle('goggles:enable-adb', () => goggles.enableAdb(gogglesLog));
handle('goggles:ar-state', () => goggles.arState(gogglesLog));
handle('goggles:sync', courses => goggles.sync(courses, gogglesLog));
handle('goggles:ar-start', () => goggles.startAr(gogglesLog));
handle('goggles:updates-available', goggles.updatesAvailable);
handle('goggles:updates', () => goggles.softwareUpdates(gogglesLog));
handle('goggles:check', goggles.check);
handle('goggles:command', goggles.command);
handle('goggles:live-start', goggles.start);
handle('goggles:live-latest', goggles.latest);
handle('goggles:live-stop', goggles.stop);
handle('display:list', () => screen.getAllDisplays().map((display, index) => ({
  id: display.id,
  label: `${display.label || `Display ${index + 1}`} · ${display.size.width} × ${display.size.height}`,
  current: display.id === screen.getDisplayMatching(window.getBounds()).id,
})));
handle('display:open', id => {
  const display = screen.getAllDisplays().find(display => display.id === id);
  if (!display) throw new Error('This monitor is no longer connected.');
  if (!restoreWindow) restoreWindow = { bounds: window.getNormalBounds(), maximized: window.isMaximized() };
  if (window.isMaximized()) window.unmaximize();
  window.setBounds(display.workArea);
  window.setFullScreen(true);
});
handle('display:close', () => { if (restoreWindow) window.setFullScreen(false); });

// g3display: stream the FPV view to the goggles
handle('g3display:connect', async serial => {
  const devices = await goggles.list();
  const target = devices.find(d => d.isGoggles3 && d.state === 'device' && (!serial || d.serial === serial));
  if (!target) throw new Error('No authorized Goggles 3 connection in ADB.');
  // one program draws there at a time
  const deadline = Date.now() + 6000;
  let ar = await goggles.arState(gogglesLog);
  while (ar.state === 'stopping' && Date.now() < deadline) {
    await new Promise(resolve => setTimeout(resolve, 250));
    ar = await goggles.arState(gogglesLog);
  }
  if (!['idle', 'failed'].includes(ar.state)) throw new Error('Choose QUIT AR in the goggles before starting the stream.');
  g3displayBridge.setOnData(chunk => {
    if (!window?.webContents?.isDestroyed()) window.webContents.send('g3display:data', chunk);
  });
  g3displayBridge.setOnClose(() => {
    if (!window?.webContents?.isDestroyed()) window.webContents.send('g3display:closed');
  });
  await g3displayBridge.connect(target.serial);
});
handle('g3display:send', data => g3displayBridge.send(data));
handle('g3display:disconnect', () => g3displayBridge.disconnect());
handle('g3display:log', line => g3displayBridge.log(line));

// the phone app fetches the courses over Wi-Fi (all of them, or an older app the editor's one), only while
// the Sync screen is open
handle('track:share-open', shared => {
  trackShare.setCourses(shared);
  return trackShare.start();
});
handle('track:share-update', shared => trackShare.setCourses(shared));
handle('track:share-close', () => trackShare.stop());

// the track editor's map backdrop
handle('map:tile', (source, z, x, y) => mapTiles.tile(source, z, x, y));
handle('map:search', query => mapTiles.search(query));

function createWindow() {
  window = new BrowserWindow({
    width: 1280,
    height: 800,
    minWidth: 640,
    minHeight: 480,
    title: core ? 'GhostGates Core PC' : 'GhostGates PC',
    backgroundColor: '#05080b',
    // The packaged exe carries build/icon.ico; in dev the window would show Electron's.
    icon: app.isPackaged ? undefined : fileURLToPath(new URL('../build/icon.ico', import.meta.url)),
    webPreferences: {
      preload: fileURLToPath(new URL('./preload.cjs', import.meta.url)),
      sandbox: true,
      contextIsolation: true,
      nodeIntegration: false,
    },
  });
  const { webContents } = window;
  webContents.setWindowOpenHandler(() => ({ action: 'deny' }));
  webContents.on('will-navigate', event => event.preventDefault());
  webContents.session.setPermissionRequestHandler((sender, permission, callback) => {
    callback(sender === webContents && sender.getURL() === rendererURL && permission === 'pointerLock');
  });
  webContents.session.setPermissionCheckHandler((sender, permission) =>
    sender === webContents && sender.getURL() === rendererURL && permission === 'pointerLock');
  webContents.on('did-start-loading', goggles.stop);
  // the page went away without saying so: its Sync screen is not open any more
  webContents.on('did-start-loading', () => trackShare.stop());
  webContents.on('render-process-gone', () => trackShare.stop());
  window.on('closed', () => {
    goggles.stop();
    trackShare.stop();
    restoreWindow = undefined;
    window = undefined;
  });
  window.on('leave-full-screen', () => {
    if (!restoreWindow) return;
    const { bounds, maximized } = restoreWindow;
    restoreWindow = undefined;
    window.setBounds(bounds);
    if (maximized) window.maximize();
    webContents.send('display:closed');
  });
  const loading = devURL ? window.loadURL(rendererURL) : window.loadFile(fileURLToPath(index));
  loading.catch(error => console.error('Could not load GhostGates PC:', error));
}

// Only one app at a time: a second one cannot read the saved courses, and its sync would take them off the goggles.
// Opening it again brings the open one to the front.
if (!app.requestSingleInstanceLock()) app.quit();
else {
  app.on('second-instance', () => {
    if (!window) return;
    if (window.isMinimized()) window.restore();
    window.focus();
  });
  void app.whenReady().then(() => {
    createWindow();
    app.on('activate', () => { if (!window) createWindow(); });
  });
}
app.on('window-all-closed', () => { if (process.platform !== 'darwin') app.quit(); });
app.on('before-quit', goggles.stop);
// quitting mid-stream: hand the goggles back to the DJI UI before the app exits (at most 5 s)
let gogglesReleased = false;
app.on('before-quit', event => {
  if (gogglesReleased || !g3displayBridge.isConnected()) return;
  event.preventDefault();
  gogglesReleased = true;
  const timeout = new Promise(resolve => setTimeout(resolve, 5000));
  void Promise.race([g3displayBridge.disconnect(), timeout]).finally(() => app.quit());
});
app.on('before-quit', () => trackShare.stop());
