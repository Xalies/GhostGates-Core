/**
 * What an add-on gets from the app. Add-ons are src/addons/*.ts (the full version): each exports install(app) and is
 * built in when the folder is there; GhostGates Core has none.
 */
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
  /** the FPV view is streaming to the goggles */
  streaming(): boolean;
  /** the course's "# route: point" flag, and setting it (undoable; message says what changed) */
  p2p(): boolean;
  setRoute(p2p: boolean, message: string): void;
  /** called after the course is shown again (gates, route) */
  onCourse(callback: () => void): void;
}

export type Addon = { install(app: AddonApp): void };
