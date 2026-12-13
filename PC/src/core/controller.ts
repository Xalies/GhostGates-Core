import type { DroneInput } from './physics';

export interface ControllerSettings {
  leftDeadzone: number;
  rightDeadzone: number;
  invertPitch: boolean;
}

export const DEFAULT_CONTROLLER_SETTINGS: Readonly<ControllerSettings> = {
  leftDeadzone: 0.15,
  rightDeadzone: 0.22,
  invertPitch: false,
};

function unit(value: number | undefined) {
  return Number.isFinite(value) ? Math.max(-1, Math.min(1, value!)) : 0;
}

function deadzone(magnitude: number, size: number) {
  return Math.max(0, (Math.min(1, magnitude) - size) / (1 - size));
}

export function controllerInput(
  pad: { axes: readonly number[]; rightPad?: readonly number[] | null },
  settings: Readonly<ControllerSettings> = DEFAULT_CONTROLLER_SETTINGS,
): DroneInput {
  const leftX = unit(pad.axes[0]);
  const leftY = unit(pad.axes[1]);
  let rightX = unit(pad.axes[2]);
  let rightY = unit(pad.axes[3]);
  let radius = Math.hypot(rightX, rightY);
  if (radius <= settings.rightDeadzone && pad.rightPad) {
    rightX = unit(pad.rightPad[0]);
    rightY = unit(pad.rightPad[1]);
    radius = Math.hypot(rightX, rightY);
  }
  const scale = radius > 0 ? deadzone(radius, settings.rightDeadzone) / radius : 0;
  return {
    throttle: Math.sign(-leftY) * deadzone(Math.abs(leftY), settings.leftDeadzone) || 0,
    yaw: Math.sign(leftX) * deadzone(Math.abs(leftX), settings.leftDeadzone) || 0,
    pitch: rightY * scale * (settings.invertPitch ? -1 : 1) || 0,
    roll: rightX * scale || 0,
  };
}
