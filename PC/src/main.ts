import * as THREE from 'three';
import { Game, routes } from './core/game';
import { Mode, RunState, RING_R, vec3, DEFAULT_GATE_COLOR, type Gate } from './core/types';
import { createDrone, stepDrone, droneSpeed, droneHeight, droneForward, DroneInput } from './core/physics';
import { serializeCourse, parseCourseFile, type TrackGeo } from './core/course';
import { setupPhoneShare } from './phone-share';
import { createCourseLibrary } from './course-library';
import { setupMapPanel } from './map-panel';
import { controllerInput } from './core/controller';
import { setupControllerPanel } from './controller-panel';
import { setupDesktopTools, type ControllerSample } from './desktop';
import type { Addon, AddonWorkspace } from './addon-api';
import { setupEditor, cloneGates } from './scene/editor';
import {
  createScene, gateRotation, ned2three,
  createGateMesh, createRingMesh,
  createDroneMesh,
} from './scene/world';

// ---- state ----
const game = new Game();
const drone = createDrone(vec3(0, 0, -2));
let time = 0;
let paused = false;
let editorMode = false;
type CameraView = 'fpv' | 'chase' | 'orbit'; // orbit: the editor and the overview, not for flying
let cameraMode: CameraView = 'fpv';
/** the app follows the workflow: design the track, test fly it (and stream that to the goggles over USB), send
    it to the phone (which takes it to the goggles); controls sit to one side */
type Workspace = 'track' | 'flight' | 'share' | 'controls' | string; // string: an add-on's
let workspace: Workspace = 'flight';
let flightCamera: CameraView = 'fpv';
/** earlier versions of the course and its location, newest last */
const undoStack: { gates: Gate[]; geo: TrackGeo | null; p2p: boolean }[] = [];
const UNDO_DEPTH = 100;

// add-ons (src/addons/*.ts, the full version), installed below once the desktop tools are up, before the page is
// wired up: they may add tabs and panels
const addonSpaces = new Map<string, AddonWorkspace>();
const courseWatchers: (() => void)[] = [];
const FIELD = 200; // m: gates stay within this of the Home Point (the editor's grid)
const EARTH_R = 6_371_000; // the goggles' Earth radius, for moving the Home Point
const PAN_LIMIT = 1500; // m: how far the editor view can go from the course (the map loads round it)
let startedFrom = ''; // startKey() when the drone was last put at the start
/** where the course is on Earth, if anywhere */
let geo: TrackGeo | null = null;
let orbitAngle = -Math.PI / 4, orbitDist = 40, orbitHeight = 25;
/** the editor's camera: straight-line distance to the target and how far it looks down */
let editorDist = 60, editorPitch = 50 * Math.PI / 180;
const EDITOR_PITCH = 50 * Math.PI / 180, TOP_PITCH = 89.5 * Math.PI / 180;
const orbitTarget = new THREE.Vector3();
const orbitLookAt = new THREE.Vector3();
const pointSize = new THREE.Vector3(); // scratch for frameCourse

// ---- input ----
const keys = new Set<string>();
let mouseX = 0, mouseY = 0, mouseLocked = false;
let previousPad: string | undefined;
let previousButtons: boolean[] = [];
let nativeController: ControllerSample | null = null;
let nativeControllerError: string | null = null;

// ---- three.js ----
const { scene, renderer, camera, setEditorView, setMapShown, setField } = createScene();
const viewport = document.getElementById('viewport')!;
viewport.appendChild(renderer.domElement);
const editor = setupEditor(game, scene, camera, renderer.domElement, {
  gateMeshes: () => gateMeshes,
  moved: positionGateMeshes,
  commit(before, message) {
    if (before) pushUndo(before);
    game.runAbort(time, true);
    game.setGates(game.gates);
    syncGateMeshes();
    if (message) editor.message(message);
  },
  undo: undoCourse,
  pinned: () => Boolean(geo?.gps),
  pan: panView,
  mapMovable: () => Boolean(geo) && !geo?.gps && mapPanel.shown(),
  dragMap: (north, east) => mapPanel.drag(north, east),
  dropMap: moveMap,
  moveHomePoint: point => moveHomePoint(point),
});
const desktop = setupDesktopTools(() => setCamera('fpv'), updateStage);
const addonModules = import.meta.glob<Addon>('./addons/*.ts', { eager: true });
if (!Object.keys(addonModules).length) document.title = 'GhostGates Core PC';
for (const key of Object.keys(addonModules).sort()) {
  addonModules[key].install({
    addWorkspace: (id, space) => { addonSpaces.set(id, space); },
    streaming: () => Boolean(desktop.streamSession()?.isStreaming),
    p2p: () => game.p2p,
    setRoute,
    onCourse: callback => { courseWatchers.push(callback); },
  });
}
const library = createCourseLibrary();
/** the editor's course as a track file, with its title */
const currentCourseText = () => serializeCourse(game.gates, library.current().name, geo, game.p2p);
const phoneShare = setupPhoneShare({
  courses() {
    const { name, changed } = library.current();
    const current = { name, text: currentCourseText(), gates: game.gates.length, changed };
    const all = library.list().map(c => c.id === library.current().id ? current
      : { name: c.name, text: c.text, gates: loadCourse(c.text).gates.length, changed: c.changed });
    return { current, all, deleted: library.deleted() };
  },
  merge({ courses, deleted }) {
    // only what reads as a course comes in, written again by this app
    const good = courses.flatMap(({ name, text, changed }) => {
      const { gates, geo: at, p2p } = loadCourse(text);
      return gates.length ? [{ name, text: serializeCourse(gates, name, at, p2p), changed }] : [];
    });
    const result = library.merge({ courses: good, deleted });
    if (result.currentTouched) showCourse('');
    else refreshCourseLibraryUi();
    return result;
  },
  canUndo: () => library.canUndoSync(),
  undo() {
    const names = library.undoSync();
    showCourse('');
    return names;
  },
});
const mapPanel = setupMapPanel(scene, {
  geo: () => geo,
  setGeo: (next, message) => changeGeo(next, message),
  goTo: goToPlace,
  pickGround: (prompt, done) => editor.pickGround(prompt, done),
  cancelPick: () => editor.cancelPick(),
  moveHomePoint,
  mapShown(shown) { setMapShown(shown); editor.setMapShown(shown); },
  message: text => editor.message(text),
});
const controlPanel = setupControllerPanel();

// 3D objects
const gateMeshes: THREE.Group[] = [];
const ringMeshes = [createRingMesh(RING_R, true), createRingMesh(RING_R, false)];
for (const mesh of ringMeshes) {
  mesh.visible = false;
  scene.add(mesh);
}
const droneMesh = createDroneMesh();
scene.add(droneMesh);

// compass (N/S/E/W markers on the ground)
const compass = new THREE.Group();
scene.add(compass);
for (const [label, nx, ny] of [['N', 0, -80], ['S', 0, 80], ['E', 80, 0], ['W', -80, 0]] as const) {
  const sprite = makeTextSprite(label, 48, '#e7e6d8');
  sprite.position.set(nx, 0.5, ny);
  compass.add(sprite);
}

// ---- init ----
game.events = {
  beep(n) { playBeep(n); },
  say(msg) { showMessage(msg); },
  sub(msg, col) { showSub(msg, col); },
  onRunFinish(mode, score, pb) { updateResults(mode, score, pb); },
};
const saved = loadCourse(library.current().text);
geo = saved.geo ?? null;
// nothing to set up under Map once the field is found
(document.getElementById('map-tools') as HTMLDetailsElement).open = !geo;
game.setGates(saved.gates, saved.p2p);
syncGateMeshes();
mapPanel.update();

// ---- HUD elements ----
const msgEl = document.getElementById('msg')!;
const subEl = document.getElementById('sub')!;
const speedEl = document.getElementById('speed')!;
const altEl = document.getElementById('alt')!;
const timerEl = document.getElementById('timer')!;
const lapsEl = document.getElementById('laps')!;
const nextEl = document.getElementById('next-gate')!;
const resultsEl = document.getElementById('results')!;
const lapStatusEl = document.getElementById('lap-status')!;
const controllerStatus = document.getElementById('controller-status')!;
const flightModeLabel = document.getElementById('flight-mode-label')!;
const pauseIndicator = document.getElementById('pause-indicator')!;
window.ghostgatesDesktop?.onControllerSample(sample => { nativeController = sample; });
window.ghostgatesDesktop?.onControllerStatus(error => { nativeControllerError = error; });
void window.ghostgatesDesktop?.controllerStatus().then(error => { nativeControllerError = error; });

// ---- UI panel ----
setupPanel();

// ---- game loop ----
let lastT = performance.now();
let width = 0, height = 0;
function loop() {
  requestAnimationFrame(loop);
  const now = performance.now();
  let dt = (now - lastT) / 1000;
  lastT = now;
  dt = Math.min(dt, 0.1);
  if (desktop.liveOpen()) return;
  const pad = pollController();
  const analog = pad ? controllerInput(pad, controlPanel.settings) : undefined;
  const flightMode = controlPanel.flightMode(Boolean(pad));
  setText(flightModeLabel, flightMode === 'acro' ? 'Acro' : 'Angle');
  controlPanel.show(analog);

  if (flying() && !paused && document.hasFocus()) {
    time += dt;

    // drone input
    const input: DroneInput = analog ?? { throttle: 0, yaw: 0, pitch: 0, roll: 0 };
    if (keys.has('w') || keys.has('arrowup')) input.throttle = 1;
    if (keys.has('s') || keys.has('arrowdown')) input.throttle = -1;
    if (keys.has('a') || keys.has('arrowleft')) input.yaw = -1;
    if (keys.has('d') || keys.has('arrowright')) input.yaw = 1;
    if (mouseLocked && !pad) {
      input.pitch = -mouseY;
      input.roll = mouseX;
      const decay = Math.exp(-8 * dt);
      mouseX *= decay;
      mouseY *= decay;
    }
    if (keys.has('i') || keys.has('k')) input.pitch = Number(keys.has('k')) - Number(keys.has('i'));
    if (keys.has('j') || keys.has('l')) input.roll = Number(keys.has('l')) - Number(keys.has('j'));
    if (keys.has(' ')) input.throttle = 1;
    if (keys.has('shift')) input.throttle = -1;

    stepDrone(drone, input, dt, flightMode);

    // update game
    game.prev = { ...game.pos };
    game.prevOk = game.posOk;
    game.pos = { ...drone.pos };
    game.posOk = true;
    const fwd = droneForward(drone);
    game.fwd = fwd;
    game.speed = droneSpeed(drone);
    game.step(time);
  }

  // ---- render ----
  updateCamera(dt);
  // the map loads round what the editor looks at, or round the drone in flight
  if (editorMode) {
    mapPanel.follow(-orbitTarget.z, orbitTarget.x);
    editor.follow(orbitTarget.x, orbitTarget.z);
  }
  else mapPanel.follow(drone.pos.x, drone.pos.y);
  updateGateMeshes();
  updateChallengeMeshes();
  updateDroneMesh();
  updateHUD();

  // While streaming, render at the goggles' resolution so each frame fills their display;
  // the canvas is letterboxed on the PC so the screen previews exactly what is sent.
  const stream = desktop.streamSession();
  const streamSize = stream?.isStreaming ? stream.frameSize : null;
  const targetWidth = streamSize?.width ?? viewport.clientWidth;
  const targetHeight = streamSize?.height ?? viewport.clientHeight;
  const pixelRatio = streamSize ? 1 : Math.min(window.devicePixelRatio, 2);
  if (width !== targetWidth || height !== targetHeight || renderer.getPixelRatio() !== pixelRatio) {
    width = targetWidth;
    height = targetHeight;
    renderer.setPixelRatio(pixelRatio);
    renderer.setSize(width, height, false);
    camera.aspect = width / Math.max(1, height);
    renderer.domElement.classList.toggle('streaming', Boolean(streamSize));
  }
  camera.updateProjectionMatrix();
  renderer.render(scene, camera);

  // capture frame for goggles display streaming (must run right after render)
  stream?.captureFrame(renderer.domElement);
}

// ---- camera ----
const DEG2RAD = Math.PI / 180;
const headTrackEuler = new THREE.Euler(0, 0, 0, 'YXZ');

function updateCamera(dt: number) {
  const p = ned2three(drone.pos);
  const headPose = desktop.headPose();
  if (cameraMode === 'fpv' && headPose) {
    // Head tracking: camera at drone position, orientation from goggles
    camera.position.copy(p);
    camera.position.y += 0.05;
    headTrackEuler.set(headPose.pitch * DEG2RAD, -headPose.yaw * DEG2RAD, -headPose.roll * DEG2RAD);
    camera.quaternion.setFromEuler(headTrackEuler);
    camera.fov = 110;
  } else if (cameraMode === 'fpv') {
    camera.position.copy(p);
    camera.position.y += 0.05; // eye height
    camera.quaternion.copy(drone.attitude);
    camera.fov = 110;
  } else if (cameraMode === 'chase') {
    const behind = vec3(
      drone.pos.x - Math.cos(drone.heading) * 6,
      drone.pos.y - Math.sin(drone.heading) * 6,
      drone.pos.z - 2,
    );
    const bp = ned2three(behind);
    camera.position.lerp(bp, Math.min(1, 5 * dt));
    camera.lookAt(p);
    camera.fov = 75;
  } else { // orbit
    if (editorMode) {
      if (keys.has('q')) orbitAngle -= 1.5 * dt;
      if (keys.has('e')) orbitAngle += 1.5 * dt;
      orbitLookAt.copy(orbitTarget);
      orbitLookAt.y = editor.placementHeight();
      const across = editorDist * Math.cos(editorPitch);
      camera.position.set(orbitTarget.x + across * Math.cos(orbitAngle), orbitLookAt.y + editorDist * Math.sin(editorPitch),
        orbitTarget.z + across * Math.sin(orbitAngle));
      camera.lookAt(orbitLookAt);
      camera.fov = 60;
      return;
    }
    if (workspace === 'share') orbitAngle += 0.12 * dt; // the overview turns slowly round the track
    const cx = orbitDist * Math.cos(orbitAngle);
    const cz = orbitDist * Math.sin(orbitAngle);
    orbitLookAt.copy(orbitTarget);
    if (editorMode) orbitLookAt.y = editor.placementHeight();
    camera.position.set(orbitTarget.x + cx, Math.max(orbitHeight, orbitLookAt.y + 15), orbitTarget.z + cz);
    camera.lookAt(orbitLookAt);
    camera.fov = 60;
  }
}

// ---- 3D object sync ----
/** gate opacity by place in the order: the next one, then the ones after it (ghostgates_core.c: LAD_A) */
const GATE_FADE = [1, 0.8, 0.62, 0.48, 0.36];
/** and how much of its brightness the colour keeps (ghostgates_core.c: LAD_DK) */
const GATE_SHADE = [1, 0.88, 0.79, 0.71, 0.65];
function syncGateMeshes() {
  for (const gate of gateMeshes) {
    const materials = new Set<THREE.Material>();
    for (const part of gate.children) {
      if (part instanceof THREE.Mesh) {
        part.geometry.dispose();
        materials.add(part.material as THREE.Material);
      } else if (part instanceof THREE.Sprite) {
        part.material.map?.dispose();
        part.material.dispose();
      }
    }
    materials.forEach(material => material.dispose());
    scene.remove(gate);
  }
  gateMeshes.length = 0;
  const banner = game.routed ? routes.point!.finish(game) : 0; // the chequered banner hangs at the finish
  for (let i = 0; i < game.gates.length; i++) {
    const g = game.gates[i];
    const isNext = i === game.next;
    const mesh = createGateMesh(g.half, g.color ?? DEFAULT_GATE_COLOR, isNext, Boolean(g.ring), i === banner);
    const p = ned2three(g.pos);
    mesh.position.copy(p);
    mesh.rotation.y = gateRotation(g.hdg);
    const number = makeTextSprite(String(i + 1), 44, '#f3f3f2', true);
    number.position.y = g.half + (i === banner ? 1.45 : 0.55);
    number.scale.set(2, 1, 1);
    mesh.add(number);
    scene.add(mesh);
    gateMeshes.push(mesh);
  }
  renderCourse();
}

/** a gate is being dragged: move the meshes without rebuilding them */
function positionGateMeshes() {
  game.gates.forEach((gate, i) => {
    const mesh = gateMeshes[i];
    if (!mesh) return;
    mesh.position.copy(ned2three(gate.pos));
    mesh.rotation.y = gateRotation(gate.hdg);
  });
}

function updateGateMeshes() {
  if (gateMeshes.length !== game.gates.length) { syncGateMeshes(); return; }
  const selected = editor.selectedIndex();
  const n = game.gates.length;
  for (let i = 0; i < n; i++) {
    // designing: every gate in its full colour; flying: they fade in course order, as in the goggles
    const step = !flying() ? 0 : game.routed && routes.point!.behind(game, i) ? GATE_FADE.length - 1 : Math.min((i - game.next + n) % n, GATE_FADE.length - 1);
    const color = game.gates[i].color ?? DEFAULT_GATE_COLOR;
    const mesh = gateMeshes[i];
    mesh.children.forEach(child => {
      if (child instanceof THREE.Mesh && !child.userData.fixed) {
        const mat = child.material as THREE.MeshStandardMaterial;
        // the selected gate keeps its colour; a yellow pane inside it marks the selection
        const pane = Boolean(child.userData.pane), tint = pane && i === selected ? 0xffd166 : color;
        const channel = (shift: number) => Math.round(((tint >> shift) & 255) * GATE_SHADE[step]) << shift;
        const shaded = channel(16) | channel(8) | channel(0);
        mat.color.setHex(shaded);
        mat.emissive.setHex(shaded);
        mat.emissiveIntensity = step === 0 ? 0.8 : 0.5;
        mat.opacity = pane ? (i === selected ? 0.4 : step === 0 ? 0.12 : 0.04) : GATE_FADE[step];
      }
    });
  }
}

function updateChallengeMeshes() {
  for (const [index, mesh] of ringMeshes.entries()) {
    const ring = game.rings[index];
    mesh.visible = game.mode === Mode.Rings && game.run !== RunState.Idle && Boolean(ring?.pos);
    if (!mesh.visible) continue;
    mesh.position.copy(ned2three(ring.pos));
    mesh.rotation.y = gateRotation(ring.hdg);
  }
}

function updateDroneMesh() {
  const p = ned2three(drone.pos);
  droneMesh.position.copy(p);
  droneMesh.quaternion.copy(drone.attitude);
  droneMesh.visible = cameraMode !== 'fpv';
}

// ---- HUD ----
function updateHUD() {
  const spd = droneSpeed(drone);
  const alt = droneHeight(drone);
  setText(speedEl, (spd * 3.6).toFixed(0));
  setText(altEl, (alt * 3.28084).toFixed(0));

  // timer
  if (game.run === RunState.Count) {
    const cd = game.countdown(time);
    timerEl.textContent = Math.ceil(cd).toString();
    timerEl.style.fontSize = '48px';
    timerEl.style.color = '#ffb020';
  } else if (game.run === RunState.Go) {
    const elapsed = time - game.runT0;
    if (game.mode === Mode.Rings) {
      timerEl.textContent = game.ringsClock.toFixed(1);
      timerEl.style.color = game.ringsClock < 5 ? '#ff4040' : '#00e0ff';
    } else if (game.mode === Mode.Race) {
      timerEl.textContent = game.fmtTime(elapsed);
      timerEl.style.color = '#fff';
    } else {
      timerEl.textContent = '';
    }
    timerEl.style.fontSize = '32px';
  } else if (game.run === RunState.Done && time - game.doneT < 15) {
    timerEl.textContent = game.fmtTime(game.score);
    timerEl.style.color = game.scorePb ? '#00ff41' : '#fff';
    timerEl.style.fontSize = '36px';
  } else {
    timerEl.textContent = '';
  }

  let progress = game.gates.length ? `Gate ${game.next + 1} / ${game.gates.length}` : '—';

  // laps
  if (game.hist.length) {
    lapsEl.innerHTML = game.hist.map((l, i) =>
      `<div${i === 0 ? ' style="color:#00ff41"' : ''}>${game.fmtTime(l)}</div>`
    ).join('');
  } else {
    lapsEl.textContent = '';
  }

  // rings
  if (game.mode === Mode.Rings && game.run === RunState.Go) {
    progress = `${game.ringsN} rings`;
  }
  setText(nextEl, progress);
  updateRunAction();
  setText(lapStatusEl, !game.gates.length ? ''
    : game.best ? `Best ${game.routed ? routes.point!.lap.toLowerCase() : 'lap'} ${game.fmtTime(game.best)}`
    : game.routed ? routes.point!.hint
    : 'Fly every gate in order and back through gate 1 to time a lap.');

  // messages fade
  if (game.msg && time - game.msgT < 3) {
    msgEl.textContent = game.msg;
    msgEl.style.opacity = String(Math.min(1, 3 - (time - game.msgT)));
  } else {
    msgEl.textContent = '';
  }
  if (game.subMsg && time - game.subT < 2.5) {
    subEl.textContent = game.subMsg;
    subEl.style.color = game.subColor;
    subEl.style.opacity = String(Math.min(1, 2.5 - (time - game.subT)));
  } else {
    subEl.textContent = '';
  }
}

// ---- results overlay ----
function updateResults(mode: Mode, score: number, pb: boolean) {
  const names: Record<Mode, string> = {
    [Mode.Free]: 'Free', [Mode.Train]: 'Training',
    [Mode.Race]: 'Race', [Mode.Rings]: 'Rings',
  };
  let html = `<div class="result-title">${names[mode]} ${pb ? '- NEW RECORD!' : 'Complete'}</div>`;
  if (mode === Mode.Rings) html += `<div class="result-score">${score} rings</div>`;
  else html += `<div class="result-score">${game.fmtTime(score)}</div>`;
  if (game.vmax > 0) html += `<div class="result-detail">Top: ${(game.vmax * 3.6).toFixed(0)} km/h</div>`;
  if (game.rLap.length) {
    html += '<div class="result-laps">';
    game.rLap.forEach((l, i) => html += `<div>Lap ${i + 1}: ${game.fmtTime(l)}</div>`);
    html += '</div>';
  }
  resultsEl.innerHTML = html;
  resultsEl.style.display = 'block';
  setTimeout(() => { resultsEl.style.display = 'none'; }, 15000);
}

// ---- UI panel ----
function setupPanel() {
  document.getElementById('btn-start')!.addEventListener('click', () => {
    startFlying();
    if (!previousPad) captureMouse();
  });

  for (const mode of ['fpv', 'chase'] as const) {
    document.getElementById(`btn-${mode}`)!.addEventListener('click', () => setCamera(mode));
  }

  for (const tab of document.querySelectorAll<HTMLButtonElement>('[data-workspace]')) {
    tab.addEventListener('click', () => selectWorkspace(tab.dataset.workspace as Workspace));
  }
  // the keys for what is on screen: the editor's, or the flying ones
  const keysDialog = document.getElementById('keys-dialog') as HTMLDialogElement;
  document.getElementById('btn-help')!.addEventListener('click', () => {
    document.getElementById('keys-editor')!.hidden = !editorMode;
    document.getElementById('keys-flight')!.hidden = editorMode;
    keys.clear();
    keysDialog.showModal();
  });
  // a click beside the dialog closes it
  keysDialog.addEventListener('click', event => { if (event.target === keysDialog) keysDialog.close(); });

  document.getElementById('btn-clear-gates')!.addEventListener('click', () => {
    if (!game.gates.length) return;
    replaceCourse([], 'Course cleared.');
  });
  document.getElementById('btn-undo')!.addEventListener('click', undoCourse);
  setupCourseLibraryUi();

  // save/load
  document.getElementById('btn-save')!.addEventListener('click', () => {
    const text = currentCourseText();
    const blob = new Blob([text], { type: 'text/plain' });
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = phoneShare.fileName(library.current().name);
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  });
  document.getElementById('btn-load')!.addEventListener('click', () => {
    const input = document.createElement('input');
    input.type = 'file';
    input.accept = '.txt';
    input.addEventListener('change', () => {
      const file = input.files?.[0];
      if (!file) return;
      file.text().then(text => {
        const loaded = parseCourseFile(text);
        // a file opened becomes a new course of the library, titled as in the file (else by the file name)
        const title = loaded.name || file.name.replace(/\.txt$/i, '');
        const entry = library.add(title, serializeCourse(loaded.gates, title, loaded.geo ?? null, loaded.p2p));
        showCourse(`Opened “${entry.name}”: ${loaded.gates.length} gates${loaded.geo?.gps ? ', GPS course' : ''}.`);
      }).catch(error => {
        editor.message(error instanceof Error ? error.message : 'Could not read the course.');
      });
    });
    input.click();
  });

  // reset drone
  document.getElementById('btn-reset')!.addEventListener('click', backToStart);

  renderer.domElement.tabIndex = 0;
  renderer.domElement.setAttribute('aria-label', 'Track view');
  // the app opens on the track editor: designing the track is what it is for
  selectWorkspace('track');
  updateStage();
}

function setText(element: HTMLElement, value: string) {
  if (element.textContent !== value) element.textContent = value;
}

function updateRunAction() {
  setText(document.getElementById('btn-start')!, paused ? 'Resume flight' : 'Start flying');
}

function startFlying() {
  if (!flying()) return;
  if (paused) togglePause();
  renderer.domElement.focus({ preventScroll: true });
}

function backToStart() {
  if (!flying()) return;
  resetDrone();
  game.runAbort(time, true);
}

/** a course of the library: its gates and location (an unreadable one opens empty) */
function loadCourse(text: string): { gates: Gate[]; geo?: TrackGeo; p2p: boolean } {
  try { return parseCourseFile(text); } catch { return { gates: [], p2p: false }; }
}

/** the library's current course goes into the editor (after New, Duplicate, Delete, a file or a pick):
    a different course, so its own undo history starts empty */
function showCourse(message: string) {
  const loaded = loadCourse(library.current().text);
  undoStack.length = 0;
  editor.deselect(); // gate 5 here is not gate 5 there
  geo = loaded.geo ?? null;
  game.runAbort(time, true);
  game.setGates(loaded.gates, loaded.p2p);
  syncGateMeshes();
  mapPanel.update();
  frameCourse();
  refreshCourseLibraryUi();
  editor.message(message);
}

function refreshCourseLibraryUi() {
  const select = document.getElementById('course-select') as HTMLSelectElement;
  const title = document.getElementById('course-title') as HTMLInputElement;
  const courses = library.list();
  const current = library.current();
  select.replaceChildren(...courses.map(c => {
    const gates = c.id === current.id ? game.gates.length : loadCourse(c.text).gates.length;
    const option = new Option(`${c.name} (${gates === 1 ? '1 gate' : `${gates} gates`})`, c.id);
    option.selected = c.id === current.id;
    return option;
  }));
  if (document.activeElement !== title) title.value = current.name;
  (document.getElementById('btn-course-delete') as HTMLButtonElement).disabled = courses.length < 2 && !game.gates.length;
}

function setupCourseLibraryUi() {
  const select = document.getElementById('course-select') as HTMLSelectElement;
  const title = document.getElementById('course-title') as HTMLInputElement;
  const titleRow = document.getElementById('course-title-row')!;
  const menu = document.getElementById('course-menu') as HTMLDetailsElement;
  /** the title field shows only while a course is being named */
  function editTitle() {
    titleRow.hidden = false;
    title.focus();
    title.select();
  }
  title.addEventListener('blur', () => { titleRow.hidden = true; });
  title.addEventListener('keydown', event => {
    if (event.key !== 'Enter' && event.key !== 'Escape') return;
    event.stopPropagation();
    title.blur();
  });
  document.getElementById('btn-course-rename')!.addEventListener('click', editTitle);
  // the menu closes when something in it is picked, on a click elsewhere, and with Esc
  menu.addEventListener('click', event => { if ((event.target as HTMLElement).closest('.menu-items button')) menu.open = false; });
  document.addEventListener('pointerdown', event => { if (!menu.contains(event.target as Node)) menu.open = false; });
  menu.addEventListener('keydown', event => {
    if (event.key !== 'Escape' || !menu.open) return;
    event.stopPropagation();
    menu.open = false;
    menu.querySelector('summary')!.focus();
  });
  select.addEventListener('change', () => {
    const picked = library.select(select.value);
    if (picked) showCourse('');
  });
  title.addEventListener('change', () => {
    // titles are unique: show the one it got ("Field 2" if "Field" was taken)
    title.value = library.rename(title.value.trim() || library.current().name);
    renderCourse();
  });
  document.getElementById('btn-course-new')!.addEventListener('click', () => {
    // on the same map: at the Home Point or, after a GPS course, where the view is
    const at = geo?.gps ? { ...placeAt(-orbitTarget.z, orbitTarget.x), gps: true } : geo;
    library.add('New course', serializeCourse([], 'New course', at));
    showCourse('');
    editTitle();
  });
  document.getElementById('btn-course-copy')!.addEventListener('click', () => {
    const from = library.current().name;
    const entry = library.add(`${from} copy`, currentCourseText());
    showCourse(`“${entry.name}” is a copy of “${from}”.`);
  });
  document.getElementById('btn-course-delete')!.addEventListener('click', () => {
    const gone = library.current().name;
    if (!window.confirm(`Delete the course “${gone}”? The next sync deletes it on the phone too. This cannot be undone (save it as a file first to keep it).`)) return;
    library.removeCurrent();
    showCourse(`Deleted “${gone}”.`);
  });
  refreshCourseLibraryUi();
}

/** `before` is the gates before a change; the location goes with them, as it was before the change */
function pushUndo(before: Gate[], geoBefore: TrackGeo | null = geo) {
  undoStack.push({ gates: before, geo: geoBefore, p2p: game.p2p });
  if (undoStack.length > UNDO_DEPTH) undoStack.shift();
}

/** a whole new course (cleared or imported): undoable, and the camera frames it */
function replaceCourse(gates: Gate[], message: string, nextGeo: TrackGeo | null = geo) {
  pushUndo(cloneGates(game.gates));
  geo = nextGeo;
  game.runAbort(time, true);
  game.setGates(gates);
  syncGateMeshes();
  mapPanel.update();
  frameCourse();
  editor.message(message);
}

/** the place on Earth `north`/`east` metres from the point the gates are measured from */
function placeAt(north: number, east: number) {
  return {
    lat: geo!.lat + north / EARTH_R * 180 / Math.PI,
    lon: geo!.lon + east / (EARTH_R * Math.cos(geo!.lat * Math.PI / 180)) * 180 / Math.PI,
  };
}

/** metres north and east of that point to a place on Earth */
function offsetTo(lat: number, lon: number) {
  return {
    north: (lat - geo!.lat) * Math.PI / 180 * EARTH_R,
    east: (lon - geo!.lon) * Math.PI / 180 * EARTH_R * Math.cos(geo!.lat * Math.PI / 180),
  };
}

/** the middle of the course, metres north and east */
function courseCentre() {
  const middle = (values: number[]) => values.length ? (Math.min(...values) + Math.max(...values)) / 2 : 0;
  return { north: middle(game.gates.map(g => g.pos.x)), east: middle(game.gates.map(g => g.pos.y)) };
}

/** a new location, or a new kind of course (undoable; `fold` joins the last undo step); the gates keep their
    offsets from the point they are measured from */
function changeGeo(next: TrackGeo | null, message: string, fold = false) {
  if (!fold || !undoStack.length) pushUndo(cloneGates(game.gates));
  const wasPinned = Boolean(geo?.gps);
  geo = next;
  if (wasPinned && !next?.gps && game.gates.some(g => Math.max(Math.abs(g.pos.x), Math.abs(g.pos.y)) > FIELD)) {
    // it gets a Home Point now, and its gates must be within reach of it: the middle of the course
    const { north, east } = courseCentre();
    if (geo) geo = { ...geo, ...placeAt(north, east) };
    for (const gate of game.gates) { gate.pos.x -= north; gate.pos.y -= east; }
    orbitTarget.x -= east;
    orbitTarget.z += north;
    game.runAbort(time, true);
    game.setGates(game.gates);
    syncGateMeshes();
  } else {
    renderCourse();
  }
  mapPanel.update();
  editor.message(message);
}

/** a place was found for the map. The gates of a GPS course stay at their own places, so only the view goes
    there; any other course comes along, with its Home Point on that place. */
function goToPlace(lat: number, lon: number, label: string) {
  if (!geo?.gps || !game.gates.length) {
    changeGeo({ lat, lon, gps: geo?.gps ?? false }, `Map at ${label}.`);
    return frameCourse();
  }
  const { north, east } = offsetTo(lat, lon);
  const centre = courseCentre();
  if (Math.hypot(north - centre.north, east - centre.east) < PAN_LIMIT) {
    orbitTarget.set(east, 0, -north);
    return editor.message(`View at ${label}. The gates stayed where they are.`);
  }
  if (!window.confirm(`“${library.current().name}” is a GPS course and stays at its own field.\n\nStart a new course at ${label}?`)) return;
  // named after the place, unless that was only coordinates
  const title = /^[-\d.]+,/.test(label) ? 'New course' : label;
  library.add(title, serializeCourse([], title, { lat, lon, gps: true }));
  showCourse('');
}

/** the editor's view moves over the ground, not too far from the course */
function panView(north: number, east: number) {
  const centre = geo?.gps ? courseCentre() : { north: 0, east: 0 };
  orbitTarget.x = THREE.MathUtils.clamp(orbitTarget.x + east, centre.east - PAN_LIMIT, centre.east + PAN_LIMIT);
  orbitTarget.z = THREE.MathUtils.clamp(orbitTarget.z - north, -centre.north - PAN_LIMIT, -centre.north + PAN_LIMIT);
  // the next pointer event must see the view as it is now
  updateCamera(0);
  camera.updateMatrixWorld();
}

/** the view goes home (H): the Home Point, or the whole course when it is a GPS course */
function viewHome() {
  if (geo?.gps) return frameCourse();
  orbitTarget.set(0, 0, 0);
  editor.message('View back on the Home Point.');
}

/** where the simulator's drone starts: the Home Point facing north or, in a GPS course, in front of gate 1 */
function startSpot() {
  const first = geo?.gps ? game.gates[0] : undefined;
  if (!first) return { north: 0, east: 0, heading: 0 };
  const back = 15;
  return { north: first.pos.x - back * Math.cos(first.hdg), east: first.pos.y - back * Math.sin(first.hdg), heading: first.hdg };
}

/** the course and start the drone was last put at */
const startKey = () => JSON.stringify([library.current().id, startSpot()]);
function resetDrone() {
  const { north, east, heading } = startSpot();
  startedFrom = startKey();
  Object.assign(drone, createDrone(vec3(north, east, -2), heading));
  game.posOk = game.prevOk = false;
}

/** the map was dragged or nudged `north`/`east` metres under the course: the course (Home Point and
    gates together) now sits over different ground */
function moveMap(north: number, east: number, fold: boolean) {
  if (!geo || Math.hypot(north, east) < 0.05) { mapPanel.drag(0, 0); return; }
  const way = `${Math.abs(north).toFixed(1)} m ${north >= 0 ? 'north' : 'south'}, ${Math.abs(east).toFixed(1)} m ${east >= 0 ? 'east' : 'west'}`;
  changeGeo({ ...geo, ...placeAt(-north, -east) }, `Map moved ${way} under the course.`, fold);
}

/** the Home Point moves to a point on the map; the gates stay over the same places on the map */
function moveHomePoint(point: { north: number; east: number }) {
  const gates = cloneGates(game.gates);
  for (const gate of gates) { gate.pos.x -= point.north; gate.pos.y -= point.east; }
  const far = gates.findIndex(gate => Math.abs(gate.pos.x) > FIELD || Math.abs(gate.pos.y) > FIELD);
  if (far >= 0) return editor.message(`Gate ${far + 1} would be more than ${FIELD} m from there. Pick a spot nearer the gates.`);
  const before = cloneGates(game.gates);
  const geoBefore = geo;
  if (geo) geo = { ...geo, ...placeAt(point.north, point.east) };
  pushUndo(before, geoBefore);
  game.runAbort(time, true);
  game.setGates(gates);
  // keep the view on the same piece of ground
  orbitTarget.x -= point.east;
  orbitTarget.z += point.north;
  syncGateMeshes();
  mapPanel.update();
  editor.message(`Home Point moved ${Math.round(Math.hypot(point.north, point.east))} m. The gates stayed where they were.`);
}

/** the course's route flag (an add-on's route flies it; see CourseRoute in core/game) */
function setRoute(p2p: boolean, message: string) {
  if (p2p === game.p2p) return;
  pushUndo(cloneGates(game.gates));
  game.runAbort(time, true);
  game.setGates(game.gates, p2p);
  syncGateMeshes();
  editor.message(message);
}

function undoCourse() {
  const before = undoStack.pop();
  if (!before) return editor.message('Nothing to undo.');
  game.runAbort(time, true);
  geo = before.geo;
  game.setGates(before.gates, before.p2p);
  syncGateMeshes();
  mapPanel.update();
  editor.message('Undone.');
}

function renderCourse() {
  editor.refresh();
  for (const watcher of courseWatchers) watcher();
  library.setText(currentCourseText());
  refreshCourseLibraryUi();
  // the made-up field, the compass and the start go with the course
  const centre = geo?.gps ? courseCentre() : { north: 0, east: 0 }, start = startSpot();
  compass.position.set(centre.east, 0, -centre.north);
  setField(centre.east, -centre.north, { x: start.east, z: -start.north, heading: start.heading });
  (document.getElementById('btn-undo') as HTMLButtonElement).disabled = !undoStack.length;
  (document.getElementById('btn-clear-gates') as HTMLButtonElement).disabled = !game.gates.length;
  updateStage();
}

function selectWorkspace(next: Workspace) {
  if (workspace === next) return;
  if (desktop.liveOpen()) void desktop.closeLive();
  if (document.pointerLockElement) document.exitPointerLock();
  const previous = workspace;
  workspace = next;
  for (const panel of document.querySelectorAll<HTMLElement>('[data-panel]')) {
    panel.hidden = panel.dataset.panel !== workspace;
  }
  for (const tab of document.querySelectorAll<HTMLButtonElement>('.workspace-nav button')) {
    tab.setAttribute('aria-pressed', String(tab.dataset.workspace === workspace));
  }
  const wasFlying = flies(previous);
  editorMode = workspace === 'track';
  if (wasFlying && !flying()) flightCamera = cameraMode;
  if (!flying()) {
    // the editor, or the overview of the track that goes to the phone
    cameraMode = 'orbit';
    frameCourse();
  } else if (!wasFlying) {
    cameraMode = flightCamera;
    const start = startSpot();
    orbitTarget.set(start.east, 0, -start.north);
    // another course, or its start moved: the drone goes to the new start
    if (startedFrom !== startKey()) resetDrone();
  }
  viewport.classList.toggle('track-editor', editorMode);
  editor.setActive(editorMode);
  editor.showLines(!flying());
  setEditorView(!flying());
  updateGogglesScan();
  // phones can fetch the courses only while Sync with phone is on screen
  if (workspace === 'share') void phoneShare.open();
  else if (previous === 'share') void phoneShare.close();
  // an add-on's workspace hears when it is the workspace, and when it is not any more
  if (previous !== workspace) addonSpaces.get(previous)?.close();
  addonSpaces.get(workspace)?.open();
  updateStage();
}

/** the drone flies everywhere but the editor, the Sync with phone overview and add-ons' workspaces */
function flying() {
  return flies(workspace);
}
function flies(where: Workspace) {
  return where !== 'track' && where !== 'share' && !addonSpaces.has(where);
}

/** scan for the USB goggles whenever Test fly is the active workspace */
function updateGogglesScan() {
  desktop.setGogglesPanelActive(workspace === 'flight');
}

function updateStage() {
  const live = desktop.liveOpen();
  const count = game.gates.length;
  const courseText = `${count} ${count === 1 ? 'gate' : 'gates'}`;
  const overview = workspace === 'share';
  const space = addonSpaces.get(workspace), inAddon = Boolean(space);
  setText(document.getElementById('stage-title')!, live ? 'Goggles live view' : editorMode ? 'Track editor' : overview ? 'Track overview' : space ? space.title : 'Test fly');
  setText(document.getElementById('stage-caption')!, live ? 'USB video feed' : space ? space.caption : `${library.current().name} · ${courseText}${geo?.gps ? ' · GPS course' : ''}`);
  const hint = live ? 'Esc closes live view'
    : editorMode ? `${geo && !geo.gps && mapPanel.shown() ? 'Right-drag' : 'Drag'} to move around · Scroll to zoom · T top view · H back to the ${geo?.gps ? 'course' : 'Home Point'}`
    : overview || inAddon ? ''
    : previousPad ? 'Left stick throttle and yaw · Right stick pitch and roll'
    : mouseLocked ? 'Mouse captured · Esc to release' : 'Click the viewport to fly with the mouse';
  setText(document.getElementById('stage-hint')!, hint);
  document.getElementById('placement-guide')!.hidden = !editorMode;
  document.getElementById('btn-help')!.hidden = overview || inAddon;
  (document.querySelector('.camera-buttons') as HTMLElement).hidden = !flying();
  viewport.classList.toggle('overview', overview || inAddon);
  for (const [id, other] of addonSpaces) if (other.view) other.view.hidden = id !== workspace;
  document.getElementById('flight-empty')!.hidden = count > 0;
  document.getElementById('stream-indicator')!.hidden = !desktop.streamSession()?.isStreaming;
  for (const mode of ['fpv', 'chase'] as const) {
    const button = document.getElementById(`btn-${mode}`) as HTMLButtonElement;
    button.setAttribute('aria-pressed', String(cameraMode === mode));
    button.disabled = live;
  }
}

function setCamera(mode: 'fpv' | 'chase') {
  if (!flying()) selectWorkspace('flight');
  cameraMode = mode;
  updateStage();
}

function frameCourse() {
  const points = game.gates.map(gate => ned2three(gate.pos));
  const bounds = new THREE.Box3().setFromPoints(points);
  bounds.getCenter(orbitTarget);
  bounds.getSize(pointSize);
  orbitDist = Math.min(400, Math.max(40, pointSize.length() * 0.9));
  orbitHeight = Math.max(25, (points.length ? bounds.max.y : 0) + 15, orbitDist * 0.83);
  if (!points.length) orbitTarget.set(0, 0, 0);
  editorDist = Math.min(600, Math.hypot(orbitDist, orbitHeight));
  if (editorMode) {
    updateCamera(0);
    camera.updateProjectionMatrix();
    camera.updateMatrixWorld();
  }
}


function togglePause() {
  paused = !paused;
  mouseX = mouseY = 0;
  pauseIndicator.hidden = !paused;
  updateRunAction();
}

function pollController() {
  const pads = Array.from(navigator.getGamepads?.() ?? []);
  const browserPad = pads.find(p => p?.connected && p.mapping === 'standard' && p.axes.length >= 4);
  const pad = nativeController ?? browserPad;
  const id = nativeController?.id ?? (browserPad ? `${browserPad.index}:${browserPad.id}` : undefined);
  const notice = pad ? `Controller connected · ${pad.id}` : nativeControllerError ?? (pads.some(Boolean)
    ? 'Open the desktop app for direct Steam Controller input or use a standard gamepad layout.'
    : 'Press a button on your controller to connect.');
  if (controllerStatus.textContent !== notice) controllerStatus.textContent = notice;
  const buttons = nativeController?.buttons ?? browserPad?.buttons.map(button => button.pressed) ?? [];
  const pressed = (index: number) => id === previousPad && buttons[index] && !previousButtons[index];
  if (pad && document.hasFocus()) {
    if (pressed(8) && desktop.displayOpen()) void desktop.closeDisplay();
    if (flying()) {
      if (pressed(0)) startFlying();
      if (pressed(1)) backToStart();
      if (pressed(3) && !desktop.displayOpen()) setCamera(cameraMode === 'fpv' ? 'chase' : 'fpv');
      if (pressed(9)) togglePause();
    }
  }
  const changedController = previousPad !== id;
  previousPad = id;
  if (changedController) updateStage();
  previousButtons = buttons;
  return document.hasFocus() ? pad : undefined;
}

// ---- input handlers ----
document.addEventListener('keydown', e => {
  if (document.querySelector('dialog[open]')) return; // Esc closes it, and no other key acts behind it
  if (e.key === 'Escape') {
    if (e.repeat) return;
    if (desktop.liveOpen()) { void desktop.closeLive(); return; }
    if (desktop.displayOpen()) { void desktop.closeDisplay(); return; }
    if (document.pointerLockElement) document.exitPointerLock();
    if (flying()) togglePause();
    return;
  }
  if (desktop.liveOpen() || (e.target instanceof HTMLElement && e.target.closest('input, select, textarea'))) return;
  if (e.target instanceof HTMLElement && e.target.closest('button, summary') && ['Enter', ' '].includes(e.key)) return;
  keys.add(e.key.toLowerCase());
  if (e.repeat) return;
  if (e.key === 'r' && e.ctrlKey) { e.preventDefault(); /* no reload while flying */ }
  if (!flying()) return; // while designing, no key leaves the editor
  if (!desktop.displayOpen()) {
    if (e.key === '1') setCamera('fpv');
    if (e.key === '2') setCamera('chase');
  }
  if (e.key === 'Enter') startFlying();
  if (e.key === 'Backspace') backToStart();
});
document.addEventListener('keyup', e => keys.delete(e.key.toLowerCase()));
window.addEventListener('blur', () => { keys.clear(); mouseX = mouseY = 0; });

renderer.domElement.addEventListener('click', e => {
  // the track editor handles its own pointer events; the overview flies nothing
  if (!flying()) return;
  if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  captureMouse();
});
document.addEventListener('pointerlockchange', () => {
  mouseLocked = document.pointerLockElement === renderer.domElement;
  viewport.classList.toggle('pointer-captured', mouseLocked);
  mouseX = mouseY = 0;
  updateStage();
});
document.addEventListener('mousemove', e => {
  if (mouseLocked && !paused) {
    mouseX = THREE.MathUtils.clamp(mouseX + e.movementX * 0.012, -1, 1);
    mouseY = THREE.MathUtils.clamp(mouseY + e.movementY * 0.012, -1, 1);
  }
});

// the editor's view: right-drag pans over the ground, Shift+right-drag turns and tilts, T looks straight down
let viewDrag: { x: number; y: number; turn: boolean } | null = null;
renderer.domElement.addEventListener('contextmenu', e => { if (editorMode) e.preventDefault(); });
renderer.domElement.addEventListener('pointerdown', e => {
  if (!editorMode || (e.button !== 2 && e.button !== 1)) return;
  viewDrag = { x: e.clientX, y: e.clientY, turn: e.shiftKey || e.button === 1 };
  renderer.domElement.setPointerCapture(e.pointerId);
  e.preventDefault();
});
renderer.domElement.addEventListener('pointermove', e => {
  if (!viewDrag) return;
  const dx = e.clientX - viewDrag.x, dy = e.clientY - viewDrag.y;
  viewDrag.x = e.clientX;
  viewDrag.y = e.clientY;
  if (viewDrag.turn) {
    orbitAngle += dx * 0.006;
    editorPitch = THREE.MathUtils.clamp(editorPitch + dy * 0.005, 12 * DEG2RAD, TOP_PITCH);
    return;
  }
  // metres per pixel where the camera looks; ground further off is foreshortened by the tilt
  const scale = 2 * editorDist * Math.tan(camera.fov * DEG2RAD / 2) / renderer.domElement.clientHeight;
  const toward = { x: -Math.cos(orbitAngle), z: -Math.sin(orbitAngle) };
  const right = { x: Math.sin(orbitAngle), z: -Math.cos(orbitAngle) };
  const along = dy * scale / Math.max(0.3, Math.sin(editorPitch));
  panView(right.z * dx * scale - toward.z * along, -right.x * dx * scale + toward.x * along);
});
const endViewDrag = (e: PointerEvent) => {
  if (!viewDrag) return;
  viewDrag = null;
  if (renderer.domElement.hasPointerCapture(e.pointerId)) renderer.domElement.releasePointerCapture(e.pointerId);
};
renderer.domElement.addEventListener('pointerup', endViewDrag);
renderer.domElement.addEventListener('pointercancel', endViewDrag);
document.addEventListener('keydown', e => {
  const key = e.key.toLowerCase();
  if (!editorMode || e.repeat || e.ctrlKey || e.metaKey || e.altKey || (key !== 't' && key !== 'h')) return;
  if (e.target instanceof HTMLElement && e.target.closest('input, select, textarea')) return;
  if (key === 'h') return viewHome();
  if (editorPitch > 80 * DEG2RAD) editorPitch = EDITOR_PITCH;
  else { editorPitch = TOP_PITCH; orbitAngle = Math.PI / 2; }
});

// orbit scroll zoom
renderer.domElement.addEventListener('wheel', e => {
  if (editorMode) {
    editorDist = THREE.MathUtils.clamp(editorDist * Math.exp(e.deltaY * 0.0012), 8, 600);
    e.preventDefault();
  } else if (cameraMode === 'orbit') {
    orbitDist = Math.max(10, Math.min(400, orbitDist + e.deltaY * 0.05));
    e.preventDefault();
  }
}, { passive: false });

// ---- audio ----
let audioCtx: AudioContext | null = null;
function playBeep(n: number) {
  if (!audioCtx) audioCtx = new AudioContext();
  for (let i = 0; i < n; i++) {
    const osc = audioCtx.createOscillator();
    const gain = audioCtx.createGain();
    osc.connect(gain);
    gain.connect(audioCtx.destination);
    osc.frequency.value = n >= 3 ? 1200 : n === 2 ? 1000 : 800;
    gain.gain.value = 0.08;
    const start = audioCtx.currentTime + i * 0.12;
    osc.start(start);
    osc.stop(start + 0.08);
  }
}

function showMessage(msg: string) {
  game.msg = msg;
  game.msgT = time;
}
function showSub(msg: string, col: string) {
  game.subMsg = msg;
  game.subT = time;
  game.subColor = col;
}

// ---- helpers ----
function captureMouse() {
  if (document.pointerLockElement === renderer.domElement) return;
  void renderer.domElement.requestPointerLock()?.catch(() => {
    setText(document.getElementById('stage-hint')!, 'Click the viewport to capture the mouse');
  });
}

function makeTextSprite(text: string, size: number, color: string, badge = false): THREE.Sprite {
  const c = document.createElement('canvas');
  c.width = 128; c.height = 64;
  const ctx = c.getContext('2d')!;
  if (badge) {
    ctx.fillStyle = '#1a1a18';
    ctx.beginPath();
    ctx.roundRect(25, 1, 78, 62, 12);
    ctx.fill();
  }
  ctx.font = `600 ${size}px "Segoe UI", sans-serif`;
  ctx.fillStyle = color;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(text, 64, 32);
  const tex = new THREE.CanvasTexture(c);
  const mat = new THREE.SpriteMaterial({ map: tex, transparent: true });
  const s = new THREE.Sprite(mat);
  s.scale.set(4, 2, 1);
  return s;
}

// start
loop();
