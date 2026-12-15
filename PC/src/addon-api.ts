/**
 * What an add-on gets from the app. Add-ons are src/addons/*.ts (the full version): each exports install(app) and is
 * built in when the folder is there; GhostGates Core has none.
 */
import type * as THREE from 'three';
import type { Game } from './core/game';
import type { Vec3 } from './core/types';

export interface AddonWorkspace {
  title: string;          // over the stage
  caption: string;
  open(): void;           // it became the workspace
  close(): void;          // another one did
  view?: HTMLElement;     // shown on the stage while it is the workspace
}

export interface AddonApp {
  /** a workspace of its own; its tab is a [data-workspace] button the add-on put in the workspace nav */
  addWorkspace(id: string, space: AddonWorkspace): void;
  /** the course's "# route: point" flag, and setting it (undoable; message says what changed) */
  p2p(): boolean;
  setRoute(p2p: boolean, message: string): void;
  /** called after the course is shown again (gates, route, add-on lines) */
  onCourse(callback: () => void): void;
  /** course-file lines that start with `prefix` ("# feature ") are the add-on's: kept with the course as they are */
  courseLines(prefix: string): void;
  /** the course's add-on lines, and changing them (undoable; message says what changed) */
  extra(): string[];
  setExtra(lines: string[], message: string): void;
  /** Vertical space available for generated gates in the current course, in metres above take-off. */
  gateBounds(read: () => { floor: number; ceiling: number }): void;
  /** the 3D scene (x east, y up, z south: see ned2three) and its camera */
  scene: THREE.Scene;
  camera: THREE.PerspectiveCamera;
  /** the Design editor is open; the next click on its ground goes to `done` (null: cancelled, Esc) */
  designing(): boolean;
  pickGround(prompt: string, done: (point: { north: number; east: number } | null) => void): void;
  message(text: string): void;
  /** every frame, after the game's step: flight time, the drone's NED position, whether it is flying (not paused) */
  onFrame(callback: (t: number, dt: number, pos: Vec3, flying: boolean) => void): void;
  /** the run, the lap and the challenges, for a time penalty; a message under the timer; beeps */
  game: Game;
  sub(text: string, color: string): void;
  beep(n: number): void;
}

export type Addon = { install(app: AddonApp): void };
