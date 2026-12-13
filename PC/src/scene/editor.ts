import * as THREE from 'three';
import type { Game } from '../core/game';
import { routes } from '../core/game';
import { DEFAULT_GATE_COLOR, GATE_COLORS, MAX_GATES, v3dist, vec3, type Gate, type Vec3 } from '../core/types';
import { createGateMesh, gateRotation, ned2three } from './world';

/** What the editor needs from the app around it. */
export interface EditorHooks {
  /** the scene meshes of game.gates, same order */
  gateMeshes(): readonly THREE.Object3D[];
  /** gates moved live (while dragging): update their meshes */
  moved(): void;
  /** game.gates was changed; `before` goes on the undo stack (null: fold into the last undo step) */
  commit(before: Gate[] | null, message: string): void;
  undo(): void;
  /** a GPS course: its gates belong to places on the map. It has no Home Point, and dragging empty ground
      moves the view, never the course */
  pinned(): boolean;
  /** the view moves `north`/`east` metres over the ground */
  pan(north: number, east: number): void;
  /** a map is showing under a course that is not pinned to it, so dragging empty ground moves the map */
  mapMovable(): boolean;
  /** the map pulled `north`/`east` metres under the course, live while dragging */
  dragMap(north: number, east: number): void;
  /** the map moved `north`/`east` metres under the course; `fold` joins the last undo step (repeated nudges) */
  dropMap(north: number, east: number, fold: boolean): void;
  /** the Home Point was dragged to `point` (metres from where it was); the gates stay where they are */
  moveHomePoint(point: { north: number; east: number }): void;
}

const DEG = Math.PI / 180;
const FIELD = 200;          // m from the centre: the grid's edge
const MAX_TOP = 61;         // m: the goggles refuse gates whose top is above 200 ft
const DRAG_PX = 4;          // pointer travel before a press on a gate becomes a drag
const NUDGE_FOLD_MS = 800;  // repeated nudges within this window are one undo step
const OUTSIDE = `Outside the grid: gates go within ${FIELD} m of the Home Point · H takes the view back to it`;
const TOO_WIDE = `Too far from the other gates: a course can be ${2 * FIELD} m across · H shows the whole course`;

export const cloneGates = (gates: readonly Gate[]): Gate[] => gates.map(g => ({ ...g, pos: { ...g.pos } }));
const heightOf = (g: Gate) => -g.pos.z;
const wrapDeg = (rad: number) => ((Math.round(rad / DEG) % 360) + 360) % 360;
const cssColor = (value: number) => `#${value.toString(16).padStart(6, '0')}`;
const colorOf = (g: Gate) => g.color ?? DEFAULT_GATE_COLOR;
const colorName = (value: number) => GATE_COLORS.find(c => c.value === value)?.name ?? cssColor(value).toUpperCase();
const metres = (m: number) => `${m >= 100 ? m.toFixed(0) : m.toFixed(1)} m`;
const bearing = (from: Vec3, to: Vec3) => Math.atan2(to.y - from.y, to.x - from.x);

/** The direction a racer flies through gate i: along the line from the gate before to the gate after. */
function courseHeading(gates: readonly Gate[], i: number, closes: boolean): number | null {
  const n = gates.length;
  if (n < 2) return null;
  if (!closes) return bearing(gates[Math.max(0, i - 1)].pos, gates[Math.min(n - 1, i + 1)].pos);
  return bearing(gates[(i - 1 + n) % n].pos, gates[(i + 1) % n].pos);
}

/** A label that keeps the same size on screen at any zoom. */
function makeLabel(color = '#f3f3f2') {
  const canvas = document.createElement('canvas');
  canvas.width = 256;
  canvas.height = 64;
  const texture = new THREE.CanvasTexture(canvas);
  texture.colorSpace = THREE.SRGBColorSpace;
  const sprite = new THREE.Sprite(new THREE.SpriteMaterial({
    map: texture, transparent: true, depthTest: false, sizeAttenuation: false,
  }));
  sprite.renderOrder = 10;
  sprite.scale.set(0.16, 0.04, 1);
  let current = '';
  return {
    sprite,
    set(text: string) {
      if (text === current) return;
      current = text;
      const ctx = canvas.getContext('2d')!;
      ctx.clearRect(0, 0, canvas.width, canvas.height);
      ctx.font = '600 34px "Segoe UI", sans-serif';
      const width = Math.min(canvas.width - 4, ctx.measureText(text).width + 28);
      ctx.fillStyle = 'rgba(26, 26, 24, 0.86)';
      ctx.beginPath();
      ctx.roundRect((canvas.width - width) / 2, 6, width, 52, 10);
      ctx.fill();
      ctx.fillStyle = color;
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      ctx.fillText(text, canvas.width / 2, 33);
      texture.needsUpdate = true;
    },
    dispose() { texture.dispose(); sprite.material.dispose(); },
  };
}
type Label = ReturnType<typeof makeLabel>;

export function setupEditor(game: Game, scene: THREE.Scene, camera: THREE.Camera, canvas: HTMLCanvasElement, hooks: EditorHooks) {
  const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
  const tools = $('editor-tools');
  const panelTitle = $('gate-panel-title');
  const doneButton = $<HTMLButtonElement>('btn-gate-done');
  const north = $<HTMLInputElement>('gate-north');
  const east = $<HTMLInputElement>('gate-east');
  const height = $<HTMLInputElement>('gate-height');
  const heading = $<HTMLInputElement>('gate-heading');
  const size = $<HTMLInputElement>('gate-size');
  const autoHeading = $<HTMLInputElement>('gate-auto-heading');
  const autoRow = $('auto-heading-row');
  const shapeButtons = [...document.querySelectorAll<HTMLButtonElement>('[data-gate-shape]')];
  const sizeLabel = $('gate-size-label');
  const colorLabel = $('gate-color-name');
  const colorAllButton = $<HTMLButtonElement>('btn-gate-color-all');
  const colorButtons = GATE_COLORS.map(({ name, value }) => {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'swatch';
    button.style.setProperty('--swatch', cssColor(value));
    button.title = name;
    button.setAttribute('aria-label', name);
    button.addEventListener('click', () => setColor(value));
    return button;
  });
  $('gate-colors').replaceChildren(...colorButtons);
  const positionFields = [$('field-north'), $('field-east')];
  const gateActions = $('gate-actions');
  const earlierButton = $<HTMLButtonElement>('btn-gate-earlier');
  const laterButton = $<HTMLButtonElement>('btn-gate-later');
  const aimButton = $<HTMLButtonElement>('btn-gate-aim');
  const deleteButton = $<HTMLButtonElement>('btn-gate-delete');
  const aimAllButton = $<HTMLButtonElement>('btn-aim-all');
  const status = $('editor-status');
  const list = $('course-gates');
  const lengthNote = $('course-length');
  const empty = $('course-empty');
  const guide = $('placement-text');

  const raycaster = new THREE.Raycaster();
  const plane = new THREE.Plane(new THREE.Vector3(0, 1, 0));
  const hit = new THREE.Vector3();
  const grid = new THREE.GridHelper(2 * FIELD, 40, 0x9a835f, 0x616960);
  grid.material.toneMapped = false;
  grid.material.transparent = true;
  grid.material.opacity = 0.55;
  grid.visible = false;
  scene.add(grid);
  // the grid's edge, easy to see over a map: gates go inside it
  const edge = new THREE.LineLoop(new THREE.BufferGeometry().setFromPoints([
    new THREE.Vector3(-FIELD, 0, -FIELD), new THREE.Vector3(FIELD, 0, -FIELD),
    new THREE.Vector3(FIELD, 0, FIELD), new THREE.Vector3(-FIELD, 0, FIELD),
  ]), new THREE.LineBasicMaterial({ color: 0xffd166, transparent: true, opacity: 0.8, toneMapped: false }));
  grid.add(edge);
  /** the middle of what the view shows: a pinned course's grid is drawn round it (it has no centre of its own) */
  const viewCentre = { x: 0, z: 0 };

  // the gate about to be placed, in both shapes (the draft's shows)
  const previewSquare = createGateMesh(0.5, 0xffaa66, true);
  const previewRing = createGateMesh(0.5, 0xffaa66, true, true);
  const preview = new THREE.Group();
  preview.add(previewSquare, previewRing);
  preview.visible = false;
  scene.add(preview);

  // course overlay: a line for every leg with its length, and a stem from the ground to each gate
  const overlay = new THREE.Group();
  overlay.visible = false;
  scene.add(overlay);
  const legMaterial = new THREE.LineBasicMaterial({ color: 0xf3f3f2, transparent: true, opacity: 0.75, depthTest: false });
  const closingMaterial = new THREE.LineDashedMaterial({ color: 0xf3f3f2, transparent: true, opacity: 0.5, dashSize: 1.5, gapSize: 1, depthTest: false });
  const stemMaterial = new THREE.LineDashedMaterial({ color: 0xc3e3e5, transparent: true, opacity: 0.6, dashSize: 0.6, gapSize: 0.6 });
  const legLabels: Label[] = [];

  // the leg from the last gate to the gate about to be placed
  const previewLeg = new THREE.Line(new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(), new THREE.Vector3()]),
    new THREE.LineDashedMaterial({ color: 0xffaa66, dashSize: 1.2, gapSize: 0.8, depthTest: false }));
  previewLeg.renderOrder = 9;
  previewLeg.visible = false;
  const previewLabel = makeLabel('#ffbd8c');
  previewLabel.sprite.visible = false;
  scene.add(previewLeg, previewLabel.sprite);

  // the Home Point: the field's origin, where the drone starts in the simulator
  const homePoint = new THREE.Group();
  const homePointRing = new THREE.Mesh(new THREE.RingGeometry(1.6, 2, 40),
    new THREE.MeshBasicMaterial({ color: 0xffd166, transparent: true, opacity: 0.9, depthTest: false, toneMapped: false }));
  homePointRing.rotation.x = -Math.PI / 2;
  homePointRing.renderOrder = 7;
  const homePointLabel = makeLabel('#ffd166');
  homePointLabel.set('Home Point');
  homePointLabel.sprite.position.y = 2.5;
  homePoint.add(homePointRing, homePointLabel.sprite);
  homePoint.position.y = 0.08;
  homePoint.visible = false;
  scene.add(homePoint);

  let active = false;
  /** a pending "click on the ground" request (moving the Home Point) */
  let groundPick: { prompt: string; done: (point: { north: number; east: number } | null) => void } | null = null;
  let selected = -1;
  let hover = -1;
  /** the settings for the next gate; the fields show these when no gate is selected */
  const draft = { height: 10, heading: 0, size: 4, ring: false, color: DEFAULT_GATE_COLOR };
  let press: { x: number; y: number; gate: number; ground: THREE.Vector3 | null } | null = null;
  /** dragging the map: the ground point first pressed, and how far the map has been pulled */
  let mapDrag: { north: number; east: number } | null = null;
  /** dragging the Home Point: where it has been pulled to, metres from where it is */
  let homePointDrag: { north: number; east: number } | null = null;
  let viewDrag = false;       // dragging empty ground to move the view
  let homePointPress = false;   // the press was on the Home Point ring
  let overHomePoint = false;
  const groundPlane = new THREE.Plane(new THREE.Vector3(0, 1, 0), 0);
  const groundHit = new THREE.Vector3();
  let drag: {
    index: number; before: Gate[]; offset: THREE.Vector3; moved: boolean;
    vertical: boolean; startY: number; startHeight: number;
  } | null = null;
  let nudge: { key: string; at: number } | null = null;

  const placementHeight = () => draft.height;
  const full = () => game.gates.length >= MAX_GATES;

  function setRay(event: PointerEvent | MouseEvent) {
    const bounds = canvas.getBoundingClientRect();
    raycaster.setFromCamera(new THREE.Vector2(
      2 * (event.clientX - bounds.left) / bounds.width - 1,
      1 - 2 * (event.clientY - bounds.top) / bounds.height,
    ), camera);
  }

  /** where gate `index` (-1: a new one) can go: within FIELD of the Home Point or, in a pinned course, anywhere
      that keeps the whole course within twice that across */
  function limits(index: number) {
    if (!hooks.pinned()) return { north: [-FIELD, FIELD], east: [-FIELD, FIELD] };
    const others = game.gates.filter((_, i) => i !== index);
    const span = (values: number[]) => [Math.max(...values) - 2 * FIELD, Math.min(...values) + 2 * FIELD];
    return { north: span(others.map(g => g.pos.x)), east: span(others.map(g => g.pos.y)) };
  }
  const clampTo = (v: number, [low, high]: number[]) => THREE.MathUtils.clamp(v, low, high);

  /** where the ray meets the level plane `h` metres up, if gate `index` can go there */
  function onPlane(h: number, index = -1): THREE.Vector3 | null {
    plane.constant = -h;
    if (!raycaster.ray.intersectPlane(plane, hit)) return null;
    const { north, east } = limits(index);
    if (-hit.z < north[0] || -hit.z > north[1] || hit.x < east[0] || hit.x > east[1]) return null;
    return hit;
  }

  /** the gate under the ray: a generous box round each frame, so the thin bars are easy to grab */
  const localRay = new THREE.Ray();
  const box = new THREE.Box3();
  const inverse = new THREE.Matrix4();
  const boxHit = new THREE.Vector3();
  function pickGate(): number {
    let best = -1;
    let bestDistance = Infinity;
    hooks.gateMeshes().forEach((mesh, i) => {
      const gate = game.gates[i];
      if (!gate) return;
      const reach = gate.half + 0.8;
      box.min.set(-reach, -reach, -1.2);
      box.max.set(reach, reach, 1.2);
      inverse.copy(mesh.matrixWorld).invert();
      localRay.copy(raycaster.ray).applyMatrix4(inverse);
      if (!localRay.intersectBox(box, boxHit)) return;
      const distance = boxHit.applyMatrix4(mesh.matrixWorld).distanceTo(raycaster.ray.origin);
      if (distance < bestDistance) { bestDistance = distance; best = i; }
    });
    return best;
  }

  const threeToNed = (p: THREE.Vector3, h: number) => vec3(-p.z, p.x, -h);

  /** the ray is on the Home Point ring (a little wider than drawn, more so when the view is far off) */
  function onHomePoint(): boolean {
    if (hooks.pinned()) return false;
    if (!raycaster.ray.intersectPlane(groundPlane, groundHit)) return false;
    const reach = 2.5 + camera.position.distanceTo(groundHit) * 0.015;
    return Math.hypot(groundHit.x, groundHit.z) < reach;
  }

  function replaceGate(index: number, change: Partial<Gate>) {
    const gate = game.gates[index];
    game.gates[index] = { ...gate, ...change, pos: { ...(change.pos ?? gate.pos) } };
  }

  // ---- the gate about to be placed ----

  function draftHeading(at: Vec3) {
    const last = game.gates[game.gates.length - 1];
    return autoHeading.checked && last ? bearing(last.pos, at) : draft.heading * DEG;
  }

  function hidePreview() {
    preview.visible = previewLeg.visible = previewLabel.sprite.visible = false;
  }

  function updatePreview() {
    hidePreview();
    if (!active || groundPick || drag || selected >= 0 || hover >= 0 || full()) return updateGuide();
    const point = onPlane(draft.height);
    if (!point) return updateGuide(hooks.pinned() ? TOO_WIDE : OUTSIDE);
    const ned = threeToNed(point, draft.height);
    const hdg = draftHeading(ned);
    preview.position.copy(point);
    preview.rotation.y = gateRotation(hdg);
    preview.scale.setScalar(draft.size);
    previewSquare.visible = !draft.ring;
    previewRing.visible = draft.ring;
    preview.visible = true;
    if (autoHeading.checked && game.gates.length) heading.value = String(wrapDeg(hdg));

    const last = game.gates[game.gates.length - 1];
    let text = `Click to place ${draft.ring ? 'ring' : 'gate'} ${game.gates.length + 1}`;
    if (last) {
      const from = ned2three(last.pos);
      const distance = v3dist(last.pos, ned);
      const positions = previewLeg.geometry.attributes.position as THREE.BufferAttribute;
      positions.setXYZ(0, from.x, from.y, from.z);
      positions.setXYZ(1, point.x, point.y, point.z);
      positions.needsUpdate = true;
      previewLeg.geometry.computeBoundingSphere();
      previewLeg.computeLineDistances();
      previewLeg.visible = true;
      previewLabel.set(metres(distance));
      previewLabel.sprite.position.copy(from).lerp(point, 0.5).y += 1.5;
      previewLabel.sprite.visible = true;
      text += ` · ${metres(distance)} from gate ${game.gates.length}`;
    }
    updateGuide(`${text} · ${draft.height} m up · ${wrapDeg(hdg)}°`);
  }

  function place(event: PointerEvent) {
    if (full()) return message(`Course is full (${MAX_GATES} gates).`);
    if (![height, heading, size].every(input => input.validity.valid)) return message('Fix the gate settings first.');
    setRay(event);
    const point = onPlane(draft.height);
    if (!point) return message(hooks.pinned() ? TOO_WIDE : `${OUTSIDE}, or use Move the Home Point to bring the grid here.`);
    const before = cloneGates(game.gates);
    const pos = threeToNed(point, draft.height);
    game.gates.push({ pos, hdg: draftHeading(pos), half: draft.size / 2, ...(draft.ring ? { ring: true } : {}),
      ...(draft.color !== DEFAULT_GATE_COLOR ? { color: draft.color } : {}) });
    hidePreview();
    hooks.commit(before, '');
  }

  // ---- selection ----

  function select(index: number) {
    selected = index >= 0 && index < game.gates.length ? index : -1;
    hidePreview();
    refresh();
  }

  function showFields() {
    const gate = game.gates[selected];
    const editing = Boolean(gate);
    panelTitle.textContent = editing ? `Gate ${selected + 1}` : 'New gate';
    doneButton.hidden = !editing;
    gateActions.hidden = aimButton.hidden = !editing;
    autoRow.hidden = editing;
    // metres from the Home Point: nothing to count from in a pinned course (drag the gate, or use the arrow keys)
    for (const field of positionFields) field.hidden = !editing || hooks.pinned();
    const set = (input: HTMLInputElement, value: number) => {
      if (document.activeElement !== input) input.value = String(Math.round(value * 100) / 100);
    };
    const ring = gate ? Boolean(gate.ring) : draft.ring;
    for (const button of shapeButtons) button.setAttribute('aria-pressed', String((button.dataset.gateShape === 'ring') === ring));
    const color = gate ? colorOf(gate) : draft.color;
    colorLabel.textContent = colorName(color);
    colorButtons.forEach((button, i) => button.setAttribute('aria-pressed', String(GATE_COLORS[i].value === color)));
    colorAllButton.disabled = game.gates.every(g => colorOf(g) === color);
    sizeLabel.textContent = ring ? 'Diameter (m)' : 'Size (m)';
    if (gate) {
      set(north, gate.pos.x);
      set(east, gate.pos.y);
      set(height, heightOf(gate));
      set(heading, wrapDeg(gate.hdg));
      set(size, 2 * gate.half);
      earlierButton.disabled = selected === 0;
      laterButton.disabled = selected === game.gates.length - 1;
      aimButton.disabled = game.gates.length < 2;
    } else {
      set(height, draft.height);
      set(heading, draft.heading);
      set(size, draft.size);
    }
    grid.position.y = (gate ? heightOf(gate) : draft.height) + 0.01;
  }

  function updateGuide(text?: string) {
    if (text === undefined) {
      if (groundPick) {
        text = groundPick.prompt;
      } else if (drag?.moved) {
        const gate = game.gates[drag.index];
        text = drag.vertical ? `Gate ${drag.index + 1} · ${heightOf(gate).toFixed(1)} m up`
          : `Gate ${drag.index + 1} · ${legText(drag.index)}`;
      } else if (hover >= 0 && hover !== selected) {
        text = `Gate ${hover + 1} · click to select, drag to move`;
      } else if (selected >= 0) {
        text = `Gate ${selected + 1} · drag or arrow keys to move · R/F height · Z/X turn · Del removes`;
      } else if (full()) {
        text = `Course is full (${MAX_GATES} gates)`;
      } else {
        text = `Place gate ${game.gates.length + 1} on the grid · R/F height · Z/X turn`;
      }
    }
    if (guide.textContent !== text) guide.textContent = text;
  }

  /** "12.0 m from gate 2 · 9.5 m to gate 4" */
  function legText(i: number) {
    const n = game.gates.length;
    const parts: string[] = [];
    if (n >= 2 && (i > 0 || game.closes)) {
      const p = (i - 1 + n) % n;
      parts.push(`${metres(v3dist(game.gates[p].pos, game.gates[i].pos))} from gate ${p + 1}`);
    }
    if (n >= 2 && (i < n - 1 || game.closes)) {
      const q = (i + 1) % n;
      parts.push(`${metres(v3dist(game.gates[i].pos, game.gates[q].pos))} to gate ${q + 1}`);
    }
    return parts.join(' · ') || 'the only gate';
  }

  // ---- the course overlay and the list ----

  function rebuildOverlay() {
    for (const child of [...overlay.children]) {
      overlay.remove(child);
      if (child instanceof THREE.Line) child.geometry.dispose();
    }
    const gates = game.gates;
    const n = gates.length;
    while (legLabels.length < n) legLabels.push(makeLabel());
    legLabels.forEach(label => { label.sprite.visible = false; });

    for (let i = 0; i < n; i++) {
      const gate = gates[i];
      const centre = ned2three(gate.pos);
      const bottom = heightOf(gate) - gate.half;
      if (bottom > 0.3) {
        const stem = new THREE.Line(new THREE.BufferGeometry().setFromPoints([
          new THREE.Vector3(centre.x, 0.02, centre.z), new THREE.Vector3(centre.x, bottom, centre.z),
        ]), stemMaterial);
        stem.computeLineDistances();
        overlay.add(stem);
      }
      const closing = i === n - 1;
      if (n < 2 || (closing && !game.closes)) continue;
      const next = gates[(i + 1) % n];
      const to = ned2three(next.pos);
      const leg = new THREE.Line(new THREE.BufferGeometry().setFromPoints([centre, to]), closing ? closingMaterial : legMaterial);
      leg.renderOrder = 8;
      if (closing) leg.computeLineDistances();
      overlay.add(leg);
      const label = legLabels[i];
      label.set(metres(v3dist(gate.pos, next.pos)));
      label.sprite.position.copy(centre).lerp(to, 0.5).y += 1.5;
      label.sprite.visible = true;
      overlay.add(label.sprite);
    }
  }

  let listedSelection = -1;
  function renderList() {
    const gates = game.gates;
    const n = gates.length;
    // the rows are made anew: keep the list where it was scrolled, and the keyboard on the row it was on
    const focused = [...list.children].findIndex(row => row.contains(document.activeElement));
    const scrolled = list.scrollTop;
    list.replaceChildren(...gates.map((gate, i) => {
      const row = document.createElement('li');
      const button = document.createElement('button');
      button.type = 'button';
      button.className = 'gate-row';
      button.setAttribute('aria-pressed', String(i === selected));
      const name = document.createElement('span');
      name.textContent = `Gate ${i + 1}`;
      name.className = gate.ring ? 'gate-name ring' : 'gate-name';
      button.title = `Gate ${i + 1}${gate.ring ? ' (ring)' : ''}`;
      name.style.setProperty('--swatch', cssColor(colorOf(gate)));
      const leg = document.createElement('span');
      const p = (i - 1 + n) % n;
      const dist = metres(v3dist(gates[p].pos, gate.pos));
      leg.textContent = (game.routed ? routes.point!.leg(game, i, dist) : null) ?? (i === 0 ? 'start/finish' : n >= 2 ? `+${dist}` : '');
      const data = document.createElement('span');
      data.textContent = `${heightOf(gate).toFixed(1)} m up · ${wrapDeg(gate.hdg)}°`;
      button.append(name, leg, data);
      button.addEventListener('click', () => select(i === selected ? -1 : i));
      row.append(button);
      return row;
    }));
    empty.hidden = n > 0;
    aimAllButton.disabled = n < 2;
    if (n >= 2) {
      let lap = 0;
      for (let i = 0; i < n; i++) if (i < n - 1 || game.closes) lap += v3dist(gates[i].pos, gates[(i + 1) % n].pos);
      lengthNote.textContent = `${n} · ${game.closes ? 'lap' : 'length'} ${metres(lap)}`;
    } else {
      lengthNote.textContent = n ? '1' : '';
    }
    if (focused >= 0) list.children[Math.min(focused, n - 1)]?.querySelector('button')?.focus({ preventScroll: true });
    list.scrollTop = scrolled;
    // a newly selected gate comes into view inside the list. Never scrollIntoView: it scrolls the whole sidebar
    // too, which took the height field away from under the mouse at every change
    if (selected !== listedSelection && selected >= 0) {
      const row = list.children[selected]?.getBoundingClientRect(), box = list.getBoundingClientRect();
      if (row && row.top < box.top) list.scrollTop += row.top - box.top;
      else if (row && row.bottom > box.bottom) list.scrollTop += row.bottom - box.bottom;
    }
    listedSelection = selected;
  }

  /** the grid, its edge and the Home Point ring, for this kind of course */
  function placeGrid() {
    const pinned = hooks.pinned();
    edge.visible = !pinned;
    homePoint.visible = active && !pinned;
    // whole squares, so the lines stay on the same ground while the view moves
    grid.position.x = pinned ? Math.round(viewCentre.x / 10) * 10 : 0;
    grid.position.z = pinned ? Math.round(viewCentre.z / 10) * 10 : 0;
  }

  /** redraw everything that shows the course; the app calls this after any change to game.gates */
  function refresh() {
    if (selected >= game.gates.length) selected = -1;
    if (hover >= game.gates.length) hover = -1;
    rebuildOverlay();
    renderList();
    showFields();
    placeGrid();
    updateGuide();
  }

  /** a short notice on the view, gone after a while */
  let messageTimer = 0;
  function message(text: string) {
    status.textContent = text;
    status.hidden = !text || !active;
    window.clearTimeout(messageTimer);
    messageTimer = window.setTimeout(() => { status.hidden = true; }, 6000);
  }

  // ---- edits to the selected gate ----

  /** change the selected gate (or the draft); repeated presses of one key fold into one undo step */
  function adjust(key: string, change: (gate: Gate) => Partial<Gate>, text: string) {
    if (selected < 0) return;
    const now = performance.now();
    const fold = nudge && nudge.key === `${key}:${selected}` && now - nudge.at < NUDGE_FOLD_MS;
    const before = fold ? null : cloneGates(game.gates);
    replaceGate(selected, change(game.gates[selected]));
    nudge = { key: `${key}:${selected}`, at: now };
    hooks.commit(before, text);
  }

  const clampHeight = (h: number, half: number) => THREE.MathUtils.clamp(h, half, MAX_TOP - half);

  function nudgeHeight(delta: number) {
    if (selected >= 0) {
      adjust('height', g => ({ pos: { ...g.pos, z: -clampHeight(heightOf(g) + delta, g.half) } }), '');
      message(`Gate ${selected + 1} at ${heightOf(game.gates[selected]).toFixed(1)} m.`);
    } else {
      draft.height = Math.round(clampHeight(draft.height + delta, draft.size / 2) * 100) / 100;
      showFields();
      message(`New gates at ${draft.height} m.`);
    }
  }

  function nudgeHeading(deltaDeg: number) {
    if (selected >= 0) {
      adjust('heading', g => ({ hdg: (wrapDeg(g.hdg) + deltaDeg) * DEG }), '');
      message(`Gate ${selected + 1} faces ${wrapDeg(game.gates[selected].hdg)}°.`);
    } else {
      autoHeading.checked = false;
      draft.heading = ((draft.heading + deltaDeg) % 360 + 360) % 360;
      showFields();
      message(`New gates face ${draft.heading}°.`);
    }
  }

  /** the selected gate, or the next one, becomes a ring or a square gate */
  function setShape(ring: boolean) {
    if (selected >= 0) {
      if (Boolean(game.gates[selected].ring) === ring) return;
      const before = cloneGates(game.gates);
      const gate = { ...game.gates[selected], pos: { ...game.gates[selected].pos } };
      if (ring) gate.ring = true; else delete gate.ring;
      game.gates[selected] = gate;
      hooks.commit(before, `Gate ${selected + 1} is a ${ring ? 'ring' : 'square gate'} now.`);
    } else {
      draft.ring = ring;
      showFields();
      updatePreview();
      message(ring ? 'New gates are rings.' : 'New gates are square.');
    }
  }

  const withColor = (gate: Gate, color: number): Gate => {
    const next = { ...gate, pos: { ...gate.pos } };
    if (color === DEFAULT_GATE_COLOR) delete next.color; else next.color = color;
    return next;
  };

  /** the selected gate, or the next ones, in this colour */
  function setColor(color: number) {
    if (selected >= 0) {
      if (colorOf(game.gates[selected]) === color) return;
      const before = cloneGates(game.gates);
      game.gates[selected] = withColor(game.gates[selected], color);
      hooks.commit(before, `Gate ${selected + 1} is ${colorName(color).toLowerCase()} now.`);
    } else {
      draft.color = color;
      showFields();
      message(`New gates are ${colorName(color).toLowerCase()}.`);
    }
  }

  function colorAll() {
    const color = selected >= 0 ? colorOf(game.gates[selected]) : draft.color;
    const before = cloneGates(game.gates);
    game.gates.forEach((gate, i) => { game.gates[i] = withColor(gate, color); });
    hooks.commit(before, `Every gate is ${colorName(color).toLowerCase()} now.`);
  }

  function removeSelected() {
    if (selected < 0) return;
    const before = cloneGates(game.gates);
    const removed = selected;
    game.gates.splice(removed, 1);
    selected = -1;
    hooks.commit(before, `Removed gate ${removed + 1}.`);
  }

  function moveSelected(step: number) {
    const to = selected + step;
    if (selected < 0 || to < 0 || to >= game.gates.length) return;
    const before = cloneGates(game.gates);
    const [gate] = game.gates.splice(selected, 1);
    game.gates.splice(to, 0, gate);
    selected = to;
    hooks.commit(before, `Gate moved to number ${to + 1}.`);
  }

  function aim(indices: number[]) {
    const before = cloneGates(game.gates);
    const headings = indices.map(i => courseHeading(before, i, game.closes));
    indices.forEach((i, k) => { if (headings[k] !== null) replaceGate(i, { hdg: headings[k]! }); });
    hooks.commit(before, indices.length === 1 ? `Gate ${indices[0] + 1} faces along the course.` : 'Every gate faces along the course.');
  }

  // ---- pointer ----

  function finishGroundPick(point: { north: number; east: number } | null) {
    const pick = groundPick;
    groundPick = null;
    updateCursor();
    updateGuide();
    pick?.done(point);
  }

  canvas.addEventListener('pointerdown', event => {
    if (!active || event.button !== 0) return;
    setRay(event);
    if (groundPick) { press = { x: event.clientX, y: event.clientY, gate: -1, ground: null }; return; }
    const gate = pickGate();
    const ground = gate < 0 && raycaster.ray.intersectPlane(groundPlane, groundHit) ? groundHit.clone() : null;
    press = { x: event.clientX, y: event.clientY, gate, ground };
    homePointPress = gate < 0 && onHomePoint();
    if (homePointPress) { canvas.setPointerCapture(event.pointerId); return; }
    if (gate < 0) return;
    if (gate !== selected) {
      select(gate);
      tools.scrollIntoView({ block: 'nearest' }); // picked in the view: its settings come up beside it
    }
    const g = game.gates[gate];
    const point = onPlane(heightOf(g), gate);
    drag = {
      index: gate, before: cloneGates(game.gates), moved: false, vertical: event.shiftKey,
      offset: point ? ned2three(g.pos).sub(point) : new THREE.Vector3(),
      startY: event.clientY, startHeight: heightOf(g),
    };
    canvas.setPointerCapture(event.pointerId);
    updateCursor();
  });

  canvas.addEventListener('pointermove', event => {
    if (!active) return;
    setRay(event);
    // press on the Home Point ring and drag: the Home Point moves, the gates stay on the same ground
    if (homePointPress && press?.ground && (event.buttons & 1) &&
        (homePointDrag || Math.hypot(event.clientX - press.x, event.clientY - press.y) >= DRAG_PX)) {
      if (!homePointDrag) {
        homePointDrag = { north: 0, east: 0 };
        hidePreview();
        updateCursor();
      }
      if (raycaster.ray.intersectPlane(groundPlane, groundHit)) {
        homePointDrag.north = clampTo(-groundHit.z, [-FIELD, FIELD]);
        homePointDrag.east = clampTo(groundHit.x, [-FIELD, FIELD]);
        homePoint.position.x = homePointDrag.east;
        homePoint.position.z = -homePointDrag.north;
        updateGuide(`Moving the Home Point ${metres(Math.hypot(homePointDrag.north, homePointDrag.east))} · the gates stay put`);
      }
      return;
    }
    // press on empty ground and drag, with nothing to slide under the course: the view moves over the ground
    if (press?.ground && !homePointPress && !groundPick && (event.buttons & 1) && !hooks.mapMovable() &&
        (viewDrag || Math.hypot(event.clientX - press.x, event.clientY - press.y) >= DRAG_PX)) {
      if (!viewDrag) {
        viewDrag = true;
        canvas.setPointerCapture(event.pointerId);
        hidePreview();
        updateCursor();
        updateGuide();
      }
      // the piece of ground first pressed stays under the pointer
      if (raycaster.ray.intersectPlane(groundPlane, groundHit)) {
        hooks.pan(groundHit.z - press.ground.z, press.ground.x - groundHit.x);
      }
      return;
    }
    // press on empty ground and drag: the map slides under the course
    if (press?.ground && !homePointPress && !groundPick && (event.buttons & 1) && hooks.mapMovable() &&
        (mapDrag || Math.hypot(event.clientX - press.x, event.clientY - press.y) >= DRAG_PX)) {
      if (!mapDrag) {
        mapDrag = { north: 0, east: 0 };
        canvas.setPointerCapture(event.pointerId);
        hidePreview();
        updateCursor();
      }
      if (raycaster.ray.intersectPlane(groundPlane, groundHit)) {
        mapDrag.north = -(groundHit.z - press.ground.z);
        mapDrag.east = groundHit.x - press.ground.x;
        hooks.dragMap(mapDrag.north, mapDrag.east);
        updateGuide(`Moving the map ${metres(Math.hypot(mapDrag.north, mapDrag.east))} · let go to drop it`);
      }
      return;
    }
    if (drag) {
      if (!drag.moved && press && Math.hypot(event.clientX - press.x, event.clientY - press.y) < DRAG_PX) return;
      drag.moved = true;
      const g = game.gates[drag.index];
      if (drag.vertical) {
        // a pixel is worth more the further away the gate is
        const scale = camera.position.distanceTo(ned2three(g.pos)) / 600;
        const h = clampHeight(drag.startHeight + (drag.startY - event.clientY) * scale, g.half);
        replaceGate(drag.index, { pos: { ...g.pos, z: -Math.round(h * 10) / 10 } });
      } else {
        const point = onPlane(heightOf(g), drag.index);
        if (point) {
          point.add(drag.offset);
          const { north: alongNorth, east: alongEast } = limits(drag.index);
          replaceGate(drag.index, { pos: vec3(clampTo(-point.z, alongNorth), clampTo(point.x, alongEast), g.pos.z) });
        }
      }
      hooks.moved();
      rebuildOverlay();
      showFields();
      updateGuide();
      return;
    }
    const over = groundPick ? -1 : pickGate();
    const ring = !groundPick && over < 0 && onHomePoint();
    if (over !== hover || ring !== overHomePoint) { hover = over; overHomePoint = ring; updateCursor(); }
    updatePreview();
    if (overHomePoint && !drag) { hidePreview(); updateGuide('Home Point · drag to move it (the gates stay put)'); }
  });

  canvas.addEventListener('pointerup', event => {
    if (!active || event.button !== 0) return;
    const wasPress = press;
    press = null;
    const wasHomePoint = homePointPress;
    homePointPress = false;
    if (wasHomePoint && canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId);
    if (homePointDrag) {
      const moved = homePointDrag;
      homePointDrag = null;
      homePoint.position.x = homePoint.position.z = 0;
      updateCursor();
      updateGuide();
      if (Math.hypot(moved.north, moved.east) >= 0.05) hooks.moveHomePoint(moved);
      return;
    }
    if (viewDrag) {
      viewDrag = false;
      if (canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId);
      updateCursor();
      updateGuide();
      return;
    }
    if (mapDrag) {
      const moved = mapDrag;
      mapDrag = null;
      if (canvas.hasPointerCapture(event.pointerId)) canvas.releasePointerCapture(event.pointerId);
      updateCursor();
      updateGuide();
      hooks.dropMap(moved.north, moved.east, false);
      return;
    }
    if (drag) {
      const done = drag;
      drag = null;
      canvas.releasePointerCapture(event.pointerId);
      if (done.moved) {
        const g = game.gates[done.index];
        hooks.commit(done.before, done.vertical ? `Gate ${done.index + 1} at ${heightOf(g).toFixed(1)} m.`
          : `Moved gate ${done.index + 1}.`);
      }
      updateCursor();
      return;
    }
    if (wasHomePoint) return; // a click on the Home Point ring places nothing
    if (!wasPress || Math.hypot(event.clientX - wasPress.x, event.clientY - wasPress.y) >= DRAG_PX) return;
    if (groundPick) {
      // anywhere on the ground: with the grid off-screen, this is how it is brought to where the view is
      setRay(event);
      if (!raycaster.ray.intersectPlane(groundPlane, groundHit)) return message('Click on the ground.');
      return finishGroundPick({ north: -groundHit.z, east: groundHit.x });
    }
    if (selected >= 0) select(-1);
    else place(event);
  });

  canvas.addEventListener('pointerleave', () => {
    if (drag) return;
    hover = -1;
    hidePreview();
    updateCursor();
    updateGuide();
  });

  function updateCursor() {
    canvas.style.cursor = groundPick ? 'crosshair' : mapDrag || viewDrag || drag || homePointDrag ? 'grabbing' : hover >= 0 || overHomePoint ? 'grab' : '';
  }

  // ---- keyboard ----

  /** the arrow keys move what they point at on screen: the selected gate, or the map under a course that is not
      pinned to it, or else the view */
  const look = new THREE.Vector3();
  function nudge2d(key: string, step: number) {
    camera.getWorldDirection(look);
    look.y = 0;
    if (look.lengthSq() < 1e-8) look.set(0, 0, -1);
    look.normalize(); // up the screen, on the ground (three.js x east, z south)
    const [along, across] = key === 'arrowup' ? [1, 0] : key === 'arrowdown' ? [-1, 0] : key === 'arrowright' ? [0, 1] : [0, -1];
    const dx = (look.x * along - look.z * across) * step, dz = (look.z * along + look.x * across) * step;
    if (selected >= 0) {
      const { north: alongNorth, east: alongEast } = limits(selected);
      adjust('move', g => ({ pos: vec3(clampTo(g.pos.x - dz, alongNorth), clampTo(g.pos.y + dx, alongEast), g.pos.z) }), '');
      return message(`Gate ${selected + 1} · ${legText(selected)}`);
    }
    if (!hooks.mapMovable()) return hooks.pan(-dz * 10, dx * 10);
    const now = performance.now();
    const fold = Boolean(nudge && nudge.key === 'map' && now - nudge.at < NUDGE_FOLD_MS);
    nudge = { key: 'map', at: now };
    hooks.dropMap(-dz, dx, fold);
  }

  document.addEventListener('keydown', event => {
    if (!active || event.target instanceof HTMLElement && event.target.closest('input, select, textarea, dialog')) return;
    const key = event.key.toLowerCase();
    if ((event.ctrlKey || event.metaKey) && key === 'z') { event.preventDefault(); nudge = null; hooks.undo(); return; }
    if (event.ctrlKey || event.metaKey || event.altKey) return;
    const fine = event.shiftKey;
    switch (key) {
      case 'r': nudgeHeight(fine ? 0.25 : 1); break;
      case 'f': nudgeHeight(fine ? -0.25 : -1); break;
      case 'z': nudgeHeading(fine ? -5 : -15); break;
      case 'x': nudgeHeading(fine ? 5 : 15); break;
      case 'delete': case 'backspace': removeSelected(); break;
      case 'g': setShape(selected >= 0 ? !game.gates[selected].ring : !draft.ring); break;
      case 'escape': if (groundPick) finishGroundPick(null); else select(-1); break;
      case 'arrowup': case 'arrowdown': case 'arrowleft': case 'arrowright':
        nudge2d(key, fine ? 0.25 : 1);
        break;
      case '[': if (game.gates.length) select(selected <= 0 ? game.gates.length - 1 : selected - 1); break;
      case ']': if (game.gates.length) select((selected + 1) % game.gates.length); break;
      default: return;
    }
    event.preventDefault();
  });

  // ---- the sidebar fields ----

  function fieldChanged(input: HTMLInputElement) {
    if (!input.validity.valid || input.value === '') return message('Enter a number in range.');
    const value = input.valueAsNumber;
    const gate = game.gates[selected];
    if (!gate) {
      if (input === height) input.value = String(draft.height = clampHeight(value, draft.size / 2));
      if (input === heading) { draft.heading = value; autoHeading.checked = false; }
      if (input === size) draft.size = value;
      showFields();
      return;
    }
    // a few clicks on a field's arrows are one undo step (adjust folds them)
    adjust(input.id, g => input === north ? { pos: { ...g.pos, x: clampTo(value, [-FIELD, FIELD]) } }
      : input === east ? { pos: { ...g.pos, y: clampTo(value, [-FIELD, FIELD]) } }
      : input === height ? { pos: { ...g.pos, z: -clampHeight(value, g.half) } }
      : input === heading ? { hdg: value * DEG }
      : { half: value / 2 }, '');
    // the field keeps the keyboard, so showFields leaves it alone: show what the gate really got
    if (input === height) input.value = String(Math.round(heightOf(game.gates[selected]) * 100) / 100);
  }
  for (const input of [north, east, height, heading, size]) {
    input.addEventListener('change', () => fieldChanged(input));
  }
  autoHeading.addEventListener('change', () => { if (!autoHeading.checked) heading.value = String(draft.heading); });
  colorAllButton.addEventListener('click', colorAll);
  for (const button of shapeButtons) button.addEventListener('click', () => setShape(button.dataset.gateShape === 'ring'));
  doneButton.addEventListener('click', () => select(-1));
  earlierButton.addEventListener('click', () => moveSelected(-1));
  laterButton.addEventListener('click', () => moveSelected(1));
  aimButton.addEventListener('click', () => { if (selected >= 0) aim([selected]); });
  deleteButton.addEventListener('click', removeSelected);
  aimAllButton.addEventListener('click', () => aim(game.gates.map((_, i) => i)));

  return {
    setActive(next: boolean) {
      active = next;
      tools.hidden = !active;
      canvas.classList.toggle('placing-gates', active);
      grid.visible = overlay.visible = active;
      drag = press = null;
      viewDrag = false;
      if (mapDrag) { mapDrag = null; hooks.dragMap(0, 0); }
      homePointDrag = null;
      homePointPress = overHomePoint = false;
      homePoint.position.x = homePoint.position.z = 0;
      hover = -1;
      if (!active) {
        status.hidden = true;
        selected = -1;
        if (groundPick) finishGroundPick(null);
      }
      hidePreview();
      updateCursor();
      refresh();
    },
    placementHeight,
    deselect: () => select(-1),
    /** the course's lines and distances, also without the editor (the Sync with phone overview) */
    showLines(shown: boolean) { overlay.visible = active || shown; },
    /** the view looks at this point of the ground (scene metres) */
    follow(x: number, z: number) {
      if (viewCentre.x === x && viewCentre.z === z) return;
      viewCentre.x = x;
      viewCentre.z = z;
      placeGrid();
    },
    selectedIndex: () => (active ? selected : -1),
    refresh,
    message,
    /** the next click on the ground goes to `done` instead of placing a gate */
    pickGround(prompt: string, done: (point: { north: number; east: number } | null) => void) {
      if (groundPick) finishGroundPick(null);
      if (!active) return done(null);
      groundPick = { prompt, done };
      select(-1);
      updateCursor();
    },
    cancelPick() { if (groundPick) finishGroundPick(null); },
    /** the grid is fainter over a map */
    setMapShown(shown: boolean) { grid.material.opacity = shown ? 0.35 : 0.55; },
  };
}
