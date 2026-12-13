import { app } from 'electron';
import { existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const VALVE = 0x28de;
const STEAM_CONTROLLER = new Set([0x1102, 0x1105, 0x1106, 0x1302, 0x1303, 0x1304]);
const SDL_GAMEPAD = 0x00002000;
const RECONNECT_INTERVAL = 750;
const DLL = app.isPackaged ? join(process.resourcesPath, 'sdl', 'SDL3.dll')
  : fileURLToPath(new URL('./vendor/SDL3.dll', import.meta.url));
const require = createRequire(import.meta.url);

export function createSteamController() {
  if (process.platform !== 'win32') return null;
  if (!existsSync(DLL)) {
    throw new Error(app.isPackaged ? 'SDL3.dll is missing. Reinstall GhostGates PC for direct Steam Controller input.'
      : 'Run npm run setup:steam to install SDL3 for direct Steam Controller input.');
  }

  const koffi = require('koffi');
  const library = koffi.load(DLL);
  const setHint = library.func('bool SDL_SetHint(const char *name, const char *value)');
  const init = library.func('bool SDL_Init(uint32_t flags)');
  const getError = library.func('const char *SDL_GetError()');
  const quit = library.func('void SDL_Quit()');
  const gamepadEvents = library.func('void SDL_SetGamepadEventsEnabled(bool enabled)');
  const joystickEvents = library.func('void SDL_SetJoystickEventsEnabled(bool enabled)');
  const update = library.func('void SDL_UpdateGamepads()');
  const attached = library.func('bool SDL_GamepadConnected(void *gamepad)');
  const list = library.func('uint32_t *SDL_GetGamepads(_Out_ int *count)');
  const vendor = library.func('uint16_t SDL_GetGamepadVendorForID(uint32_t id)');
  const product = library.func('uint16_t SDL_GetGamepadProductForID(uint32_t id)');
  const free = library.func('void SDL_free(void *memory)');
  const open = library.func('void *SDL_OpenGamepad(uint32_t id)');
  const close = library.func('void SDL_CloseGamepad(void *gamepad)');
  const axis = library.func('int16_t SDL_GetGamepadAxis(void *gamepad, int axis)');
  const button = library.func('bool SDL_GetGamepadButton(void *gamepad, int button)');
  const touchpads = library.func('int SDL_GetNumGamepadTouchpads(void *gamepad)');
  const finger = library.func('bool SDL_GetGamepadTouchpadFinger(void *gamepad, int touchpad, int finger, _Out_ bool *down, _Out_ float *x, _Out_ float *y, void *pressure)');

  // The browser handles standard pads, so SDL only needs the Steam HID driver.
  setHint('SDL_JOYSTICK_HIDAPI_STEAM', '1');
  setHint('SDL_JOYSTICK_RAWINPUT', '0');
  setHint('SDL_JOYSTICK_WGI', '0');
  setHint('SDL_JOYSTICK_DIRECTINPUT', '0');
  setHint('SDL_XINPUT_ENABLED', '0');
  if (!init(SDL_GAMEPAD)) throw new Error(getError());
  gamepadEvents(false);
  joystickEvents(false);

  let device;
  let hasRightPad = false;
  let nextProbe = 0;

  function disconnect() {
    if (device) close(device);
    device = undefined;
  }

  function connect() {
    const count = [0];
    const ids = list(count);
    if (!ids) return;
    try {
      for (const id of count[0] ? koffi.decode(ids, 'uint32_t', count[0]) : []) {
        if (vendor(id) !== VALVE || !STEAM_CONTROLLER.has(product(id))) continue;
        device = open(id);
        if (device) {
          hasRightPad = touchpads(device) > 1;
          return;
        }
      }
    } finally {
      free(ids);
    }
  }

  return {
    sample(now) {
      update();
      if (device && !attached(device)) disconnect();
      if (!device && now >= nextProbe) {
        nextProbe = now + RECONNECT_INTERVAL;
        connect();
      }
      if (!device) return null;

      const axes = [0, 1, 2, 3].map(index => {
        const value = axis(device, index);
        return value < 0 ? value / 32768 : value / 32767;
      });
      const buttons = Array(10).fill(false);
      // Slots 0–3 match Chromium's standard layout. SDL puts Back and Start at 4 and 6.
      for (const index of [0, 1, 2, 3]) buttons[index] = button(device, index);
      buttons[8] = button(device, 4);
      buttons[9] = button(device, 6);
      let rightPad = null;
      if (hasRightPad) {
        const down = [false], x = [0.5], y = [0.5];
        if (finger(device, 1, 0, down, x, y, null) && down[0]) {
          rightPad = [2 * x[0] - 1, 2 * y[0] - 1];
        }
      }
      return { id: 'Steam Controller (direct HID)', axes, buttons, rightPad };
    },
    dispose() {
      disconnect();
      quit();
      library.unload();
    },
  };
}
