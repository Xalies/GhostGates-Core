export const GATE_HALF = 2.0;
export const MAX_GATES = 32;
export const PASS_SLACK = 1.5;
export const RING_R = 2.5;
export const RINGS_START = 20.0;
export const CH_RANGE = 80.0;
export const CH_MIN_H = 4.0;
export const CH_MAX_H = 40.0;
export const CD_SEC = 3.0;
export const RESULT_SEC = 15.0;
export const MAX_LAPS = 20;
export const NHIST = 6;

export enum Mode { Free, Train, Race, Rings }
export enum RunState { Idle, Count, Go, Done }

export interface Vec3 { x: number; y: number; z: number; }

export interface Gate {
  pos: Vec3;   // NED metres (x=north, y=east, z=down, so z negative = up)
  hdg: number; // radians
  half: number; // half the side of a square gate, the radius of a ring
  /** a ring: a pass counts inside its circle (a square gate counts inside its square) */
  ring?: boolean;
  /** 0xRRGGBB; without one the gate is DEFAULT_GATE_COLOR */
  color?: number;
}

/** colours that show up in the goggles; the first is the goggles' own green for gates without a colour */
export const GATE_COLORS: readonly { name: string; value: number }[] = [
  { name: 'Green', value: 0x00ff40 }, { name: 'Cyan', value: 0x20d0ff }, { name: 'Blue', value: 0x5090ff },
  { name: 'Purple', value: 0xa070ff }, { name: 'Pink', value: 0xff4fd0 }, { name: 'Red', value: 0xff4040 },
  { name: 'Orange', value: 0xff8c1a }, { name: 'Yellow', value: 0xffe820 },
];
export const DEFAULT_GATE_COLOR = GATE_COLORS[0].value;

export interface Ring {
  pos: Vec3;
  hdg: number;
}

export function vec3(x = 0, y = 0, z = 0): Vec3 { return { x, y, z }; }
export function v3dist(a: Vec3, b: Vec3): number {
  const dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
  return Math.sqrt(dx * dx + dy * dy + dz * dz);
}
export function v3len(v: Vec3): number { return Math.sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
