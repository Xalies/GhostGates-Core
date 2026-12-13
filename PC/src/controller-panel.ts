import { DEFAULT_CONTROLLER_SETTINGS } from './core/controller';
import type { DroneInput, FlightMode } from './core/physics';

const SETTINGS_KEY = 'ghostgates-flight-controls';
const AXES = ['throttle', 'yaw', 'pitch', 'roll'] as const;
type FlightPreference = FlightMode | 'auto';

export function setupControllerPanel() {
  const panel = document.querySelector<HTMLDetailsElement>('#controller-panel')!;
  const left = document.querySelector<HTMLInputElement>('#controller-left-deadzone')!;
  const right = document.querySelector<HTMLInputElement>('#controller-right-deadzone')!;
  const invert = document.querySelector<HTMLInputElement>('#controller-invert-pitch')!;
  const mode = document.querySelector<HTMLSelectElement>('#flight-handling')!;
  const meters = AXES.map(axis => document.querySelector<HTMLMeterElement>(`#controller-${axis}`)!);
  const settings = { ...DEFAULT_CONTROLLER_SETTINGS };
  let preference: FlightPreference = 'auto';

  function zone(value: unknown, fallback: number) {
    return typeof value === 'number' && Number.isFinite(value) ? Math.max(0, Math.min(0.5, value)) : fallback;
  }

  try {
    const saved = JSON.parse(localStorage.getItem(SETTINGS_KEY) ?? '{}') ?? {};
    settings.leftDeadzone = zone(saved.leftDeadzone, settings.leftDeadzone);
    settings.rightDeadzone = zone(saved.rightDeadzone, settings.rightDeadzone);
    settings.invertPitch = saved.invertPitch === true;
    if (saved.mode === 'acro' || saved.mode === 'angle') preference = saved.mode;
  } catch {
    // Settings are optional when storage is unavailable.
  }

  function syncFields() {
    left.value = String(Math.round(settings.leftDeadzone * 100));
    right.value = String(Math.round(settings.rightDeadzone * 100));
    invert.checked = settings.invertPitch;
    mode.value = preference;
  }
  syncFields();

  for (const field of [left, right, invert, mode]) {
    field.addEventListener('change', () => {
      settings.leftDeadzone = zone(left.valueAsNumber / 100, settings.leftDeadzone);
      settings.rightDeadzone = zone(right.valueAsNumber / 100, settings.rightDeadzone);
      settings.invertPitch = invert.checked;
      preference = mode.value as FlightPreference;
      syncFields();
      try {
        localStorage.setItem(SETTINGS_KEY, JSON.stringify({ ...settings, mode: preference }));
      } catch {
        // The updated settings still apply to this session.
      }
    });
  }

  return {
    settings,
    flightMode(hasController: boolean): FlightMode {
      return preference === 'auto' ? (hasController ? 'acro' : 'angle') : preference;
    },
    show(inputs?: DroneInput) {
      if (!panel.open) return;
      for (const [index, axis] of AXES.entries()) {
        const value = Math.round((inputs?.[axis] ?? 0) * 100);
        const meter = meters[index];
        if (meter.value === value) continue;
        meter.value = value;
        const track = meter.parentElement!;
        track.style.setProperty('--axis-start', `${50 + Math.min(0, value) / 2}%`);
        track.style.setProperty('--axis-width', `${Math.abs(value) / 2}%`);
      }
    },
  };
}
