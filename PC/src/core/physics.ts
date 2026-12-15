import { Euler, Quaternion, Vector3 } from 'three';
import { type Vec3, vec3, v3len } from './types';

export interface DroneState {
  pos: Vec3;
  vel: Vec3;
  attitude: Quaternion;
  heading: number; // clockwise from north
  yawTarget: number;
  throttle: number; // motor thrust fraction, 0–1
}

export interface DroneInput {
  throttle: number; // -1 at zero thrust, 0 at level hover thrust, 1 at full thrust
  yaw: number;
  pitch: number; // positive is nose up
  roll: number;  // positive is right wing down
}

const GRAVITY = 9.81;
const MAX_THRUST = 32;
const LEVEL_HOVER = GRAVITY / MAX_THRUST;
const LINEAR_DRAG = 0.1;
const QUADRATIC_DRAG = 0.009;
const MAX_YAW_RATE = 3.5;
const MAX_TILT = 0.87;
const ANGLE_RESPONSE = 14;
const MOTOR_RESPONSE = 22;
const STEP_LIMIT = 1 / 120;

const worldDirection = new Vector3();
const rotation = new Quaternion();
const angleTarget = new Euler(0, 0, 0, 'YXZ');

export function createDrone(pos = vec3(0, 0, -2), heading = 0): DroneState {
  return {
    pos: { ...pos },
    vel: vec3(),
    attitude: new Quaternion().setFromEuler(new Euler(0, -heading, 0, 'YXZ')),
    heading,
    yawTarget: heading,
    throttle: LEVEL_HOVER,
  };
}

/** The drone levels itself: the right stick sets a tilt, and the throttle is manual, level-hover thrust in the middle. */
export function stepDrone(s: DroneState, input: DroneInput, dt: number): void {
  // A long render frame must not become one large physics jump.
  const steps = Math.max(1, Math.ceil(dt / STEP_LIMIT));
  const stepTime = dt / steps;
  for (let i = 0; i < steps; i++) integrate(s, input, stepTime);
}

function integrate(s: DroneState, input: DroneInput, dt: number): void {
  s.yawTarget += input.yaw * MAX_YAW_RATE * dt;
  angleTarget.set(input.pitch * MAX_TILT, -s.yawTarget, -input.roll * MAX_TILT);
  s.attitude.slerp(rotation.setFromEuler(angleTarget), 1 - Math.exp(-ANGLE_RESPONSE * dt));

  worldDirection.set(0, 0, -1).applyQuaternion(s.attitude);
  if (Math.hypot(worldDirection.x, worldDirection.z) > 0.05) {
    s.heading = Math.atan2(worldDirection.x, -worldDirection.z);
  }

  // Stick centre maps to the thrust needed for level hover. Tilting the quad
  // redirects that thrust without changing its magnitude.
  const throttleRange = input.throttle > 0 ? 1 - LEVEL_HOVER : LEVEL_HOVER;
  const target = LEVEL_HOVER + input.throttle * throttleRange;
  s.throttle += (target - s.throttle) * (1 - Math.exp(-MOTOR_RESPONSE * dt));
  worldDirection.set(0, s.throttle * MAX_THRUST, 0).applyQuaternion(s.attitude);

  // Attitude uses Three.js east, up, south. Position and velocity use NED.
  s.vel.x -= worldDirection.z * dt;
  s.vel.y += worldDirection.x * dt;
  s.vel.z += (GRAVITY - worldDirection.y) * dt;
  const drag = Math.exp(-(LINEAR_DRAG + QUADRATIC_DRAG * v3len(s.vel)) * dt);
  s.vel.x *= drag;
  s.vel.y *= drag;
  s.vel.z *= drag;

  s.pos.x += s.vel.x * dt;
  s.pos.y += s.vel.y * dt;
  s.pos.z += s.vel.z * dt;
  if (s.pos.z > -0.3) {
    s.pos.z = -0.3;
    s.vel.z = Math.min(s.vel.z, 0);
    const groundFriction = Math.exp(-5 * dt);
    s.vel.x *= groundFriction;
    s.vel.y *= groundFriction;
  }
}

export function droneSpeed(s: DroneState): number { return v3len(s.vel); }
export function droneHeight(s: DroneState): number { return -s.pos.z; }
export function droneForward(s: DroneState): Vec3 {
  worldDirection.set(0, 0, -1).applyQuaternion(s.attitude);
  return vec3(-worldDirection.z, worldDirection.x, -worldDirection.y);
}
