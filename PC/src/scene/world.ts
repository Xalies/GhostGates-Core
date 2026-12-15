/* three.js scene: ground, sky, lighting, camera modes.
   NED to Three.js: ghostgates (x=north, y=east, z=down) → Three.js (x=east, y=up, z=south).
   conversion: three.x = ned.y, three.y = -ned.z, three.z = -ned.x */

import { tokenHex } from '../theme';
import * as THREE from 'three';
import { Vec3 } from '../core/types';

export function ned2three(v: Vec3): THREE.Vector3 {
  return new THREE.Vector3(v.y, -v.z, -v.x);
}

// The gate and torus are built in XY, with a local +Z normal. In the scene,
// a NED heading points toward (sin(heading), 0, -cos(heading)).
export function gateRotation(heading: number): number {
  return Math.PI - heading;
}

export function createScene() {
  const scene = new THREE.Scene();
  scene.background = new THREE.Color(0xb7c4bc);
  scene.fog = new THREE.Fog(0xb7c4bc, 140, 580);

  const renderer = new THREE.WebGLRenderer({ antialias: true, preserveDrawingBuffer: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
  renderer.shadowMap.enabled = true;
  renderer.shadowMap.type = THREE.PCFSoftShadowMap;
  // Trees are the only shadow casters, and their transforms are static.
  renderer.shadowMap.autoUpdate = false;
  renderer.shadowMap.needsUpdate = true;
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  renderer.toneMappingExposure = 1.05;

  const camera = new THREE.PerspectiveCamera(110, 1, 0.1, 1000);

  // sky gradient
  const skyGeo = new THREE.SphereGeometry(700, 32, 16);
  const skyMat = new THREE.ShaderMaterial({
    side: THREE.BackSide,
    // drawn first and behind everything: the ground further off than the sky's radius must not be hidden
    depthTest: false,
    depthWrite: false,
    toneMapped: false,
    uniforms: {
      topColor: { value: new THREE.Color(0x547b91) },
      horizonColor: { value: new THREE.Color(0xcbd5c7) },
      groundColor: { value: new THREE.Color(0x566654) },
    },
    vertexShader: `varying vec3 vWorldPos;
      void main() { vec4 wp = modelMatrix * vec4(position, 1.0); vWorldPos = wp.xyz; gl_Position = projectionMatrix * viewMatrix * wp; }`,
    fragmentShader: `uniform vec3 topColor; uniform vec3 horizonColor; uniform vec3 groundColor; varying vec3 vWorldPos;
      void main() {
        vec3 direction = normalize(vWorldPos - cameraPosition);
        float h = direction.y;
        vec3 col = h > 0.0 ? mix(horizonColor, topColor, pow(h, 0.57)) : mix(horizonColor, groundColor, pow(-h, 0.3));
        float sunlight = pow(max(0.0, dot(direction, normalize(vec3(-0.57, 0.12, -0.78)))), 14.0);
        col += vec3(0.12, 0.065, 0.025) * sunlight;
        gl_FragColor = vec4(col, 1.0);
        #include <colorspace_fragment>
      }`,
  });
  // the sky goes wherever the camera goes, so it is never left behind when the editor pans far
  const sky = new THREE.Mesh(skyGeo, skyMat);
  sky.frustumCulled = false;
  sky.renderOrder = -100;
  sky.onBeforeRender = (_renderer, _scene, cam) => { sky.position.copy(cam.position); sky.updateMatrixWorld(); };
  scene.add(sky);
  const ridges = [addRidge(scene, 420, 0x99aaa4, 12, 1.4), addRidge(scene, 295, 0x778d80, 8, 0.3)];

  // ground grid
  const gridSize = 400;
  const gridTex = makeGridTexture(gridSize);
  gridTex.anisotropy = Math.min(8, renderer.capabilities.getMaxAnisotropy());
  const groundGeo = new THREE.PlaneGeometry(gridSize, gridSize);
  const groundMat = new THREE.MeshStandardMaterial({
    map: gridTex, color: 0xc0c9b7, roughness: 0.94,
  });
  const ground = new THREE.Mesh(groundGeo, groundMat);
  ground.rotation.x = -Math.PI / 2;
  ground.receiveShadow = true;
  scene.add(ground);

  // lighting
  const amb = new THREE.HemisphereLight(0xd9e7eb, 0x586452, 1.45);
  scene.add(amb);
  const sun = new THREE.DirectionalLight(0xffefd9, 2.15);
  sun.position.set(-55, 65, -38);
  sun.castShadow = true;
  sun.shadow.mapSize.set(2048, 2048);
  sun.shadow.camera.near = 1;
  sun.shadow.camera.far = 300;
  sun.shadow.camera.left = -100;
  sun.shadow.camera.right = 100;
  sun.shadow.camera.top = 100;
  sun.shadow.camera.bottom = -100;
  scene.add(sun);

  const launchRing = new THREE.Mesh(new THREE.RingGeometry(2.9, 3, 48),
    new THREE.MeshBasicMaterial({ color: 0xd4d8c6, transparent: true, opacity: 0.62 }));
  launchRing.rotation.x = -Math.PI / 2;
  launchRing.position.set(0, 0.06, -3);
  scene.add(launchRing);

  const scenery = addScenery(scene);
  const fog = scene.fog;
  let editorView = false, mapShown = false;
  const applyView = () => {
    // the map replaces the ground and the made-up trees; the editor looks down from far off, without fog
    ground.visible = !mapShown;
    scenery.visible = !mapShown;
    for (const ridge of ridges) ridge.visible = !mapShown; // made-up hills would stand on the real map
    scene.fog = editorView ? null : fog;
  };

  return {
    scene, renderer, camera,
    setEditorView(active: boolean) {
      editorView = active;
      groundMat.map = active ? null : gridTex;
      groundMat.color.setHex(active ? 0x64735f : 0xc0c9b7);
      groundMat.needsUpdate = true;
      applyView();
    },
    /** the made-up field goes round the course, and the launch ring in front of where the drone starts
        (scene metres): a GPS course can be anywhere */
    setField(x: number, z: number, start: { x: number; z: number; heading: number }) {
      for (const part of [ground, scenery, ...ridges]) { part.position.x = x; part.position.z = z; }
      launchRing.position.set(start.x + 3 * Math.sin(start.heading), 0.06, start.z - 3 * Math.cos(start.heading));
    },
    setMapShown(shown: boolean) {
      mapShown = shown;
      applyView();
    },
  };
}

function addRidge(scene: THREE.Scene, radius: number, color: number, base: number, phase: number): THREE.Mesh {
  const positions: number[] = [];
  const indices: number[] = [];
  const segments = 120;
  for (let i = 0; i <= segments; i++) {
    const angle = i / segments * Math.PI * 2;
    const x = radius * Math.cos(angle), z = radius * Math.sin(angle);
    const height = base + 11 * (1 + Math.sin(3 * angle + phase)) + 6 * Math.sin(7 * angle - phase)
      + 3 * Math.sin(13 * angle + phase);
    positions.push(x, -8, z, x, height, z);
    if (i < segments) indices.push(2 * i, 2 * i + 1, 2 * i + 2, 2 * i + 1, 2 * i + 3, 2 * i + 2);
  }
  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.Float32BufferAttribute(positions, 3));
  geometry.setIndex(indices);
  const ridge = new THREE.Mesh(geometry, new THREE.MeshBasicMaterial({ color, side: THREE.DoubleSide, fog: false, toneMapped: false }));
  scene.add(ridge);
  return ridge;
}

function makeGridTexture(size: number): THREE.CanvasTexture {
  const c = document.createElement('canvas');
  c.width = c.height = 1024;
  const ctx = c.getContext('2d')!;
  ctx.fillStyle = '#66755d';
  ctx.fillRect(0, 0, c.width, c.height);
  for (let y = 0; y < c.height; y += 4) {
    for (let x = 0; x < c.width; x += 4) {
      const grain = Math.sin(0.126 * x + 0.34 * y) + Math.cos(0.11 * y - 0.27 * x);
      const tone = Math.round(106 + grain * 4 + 5 * Math.sin(x * 0.022 + y * 0.013));
      ctx.fillStyle = `rgb(${tone}, ${tone + 15}, ${tone - 11})`;
      ctx.fillRect(x, y, 4, 4);
    }
  }
  ctx.lineWidth = 1;
  const step = c.width / (size / 10); // 10m grid cells
  for (let i = 0; i <= size / 10; i++) {
    const p = i * step;
    ctx.strokeStyle = i % 5 === 0 ? '#bdc4a6' : '#8a9780';
    ctx.beginPath(); ctx.moveTo(p, 0); ctx.lineTo(p, c.height); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(0, p); ctx.lineTo(c.width, p); ctx.stroke();
  }
  const tex = new THREE.CanvasTexture(c);
  tex.colorSpace = THREE.SRGBColorSpace;
  tex.wrapS = tex.wrapT = THREE.RepeatWrapping;
  tex.repeat.set(1, 1);
  return tex;
}

function addScenery(parent: THREE.Scene): THREE.Group {
  const scene = new THREE.Group();
  parent.add(scene);
  const treeMat = new THREE.MeshStandardMaterial({ color: 0x314d3a, roughness: 0.8 });
  const trunkMat = new THREE.MeshStandardMaterial({ color: 0x534738, roughness: 0.9 });
  let seed = 513;
  const random = () => ((seed = (Math.imul(1664525, seed) + 1013904223) >>> 0) / 0x100000000);
  for (let i = 0; i < 55; i++) {
    const x = (random() - 0.5) * 320;
    const z = (random() - 0.5) * 320;
    if (Math.abs(x) < 60 && Math.abs(z) < 60) continue; // keep the flying area clear
    const h = 3 + random() * 5;
    const trunk = new THREE.Mesh(new THREE.CylinderGeometry(0.15, 0.25, h * 0.4), trunkMat);
    trunk.position.set(x, h * 0.2, z);
    trunk.castShadow = true;
    scene.add(trunk);
    const crown = new THREE.Mesh(new THREE.ConeGeometry(1 + random(), h * 0.6, 7), treeMat);
    crown.position.set(x, h * 0.4 + h * 0.3, z);
    crown.castShadow = true;
    scene.add(crown);
  }
  return scene;
}

/** A gate as the goggles draw it: a square frame or a `ring`, with bold corners, slimmer sides, dark edges and a second,
    thinner frame behind it (the far side, as the course is flown); `start` adds the start/finish banner. What each part is
    stands in userData.part ('frame', 'back', 'core': the light in the next gate's corners, 'edge', 'pane'); parts with
    userData.fixed keep their own colours when the gate is recoloured. */
export function createGateMesh(half: number, color: number, next: boolean, ring = false, start = false, thickness = 0.2): THREE.Group {
  const g = new THREE.Group();
  const s = half, depth = 0.2 * s + 1.5 * thickness;
  const plain = (opacity: number) => new THREE.MeshBasicMaterial({ color, transparent: true, opacity, toneMapped: false });
  const frame = plain(1), back = plain(0.75), core = plain(next ? 1 : 0);
  const edge = new THREE.MeshBasicMaterial({ color: 0x000000, transparent: true, opacity: 0.45, side: THREE.BackSide, depthWrite: false });
  const add = (geometry: THREE.BufferGeometry, material: THREE.Material, part: string, at?: [number, number, number], turn = 0) => {
    const mesh = new THREE.Mesh(geometry, material);
    if (at) mesh.position.set(...at);
    mesh.rotation.z = turn;
    mesh.userData.part = part;
    g.add(mesh);
  };
  // the see-through pane inside the frame: only for picking a gate out in Design
  const pane = new THREE.MeshBasicMaterial({ color, transparent: true, opacity: 0, side: THREE.DoubleSide, depthWrite: false, toneMapped: false });
  add(ring ? new THREE.CircleGeometry(s, 48) : new THREE.PlaneGeometry(2 * s, 2 * s), pane, 'pane');
  const bold = 1.3 * thickness, slim = 0.6 * thickness, rim = 0.3 * thickness;
  if (ring) {
    add(new THREE.TorusGeometry(s, slim / 2, 8, 64), frame, 'frame');
    add(new THREE.TorusGeometry(s, slim / 2 + rim / 2, 8, 64), edge, 'edge');
    add(new THREE.TorusGeometry(s, slim / 3, 6, 48), back, 'back', [0, 0, depth]);
    for (let q = 0; q < 4; q++) { // bold where a square has its corners
      const from = Math.PI / 4 + q * Math.PI / 2 - Math.PI / 8;
      add(new THREE.TorusGeometry(s, bold / 2, 8, 14, Math.PI / 4), frame, 'frame', undefined, from);
      add(new THREE.TorusGeometry(s, bold / 2 + rim / 2, 8, 14, Math.PI / 4), edge, 'edge', undefined, from);
    }
  } else {
    for (let side = 0; side < 4; side++) {
      const turn = side * Math.PI / 2, c = Math.round(Math.cos(turn)), n = Math.round(Math.sin(turn));
      const bar = (x: number, length: number, thick: number, deep: number, material: THREE.Material, part: string, z = 0) =>
        add(new THREE.BoxGeometry(length, thick, deep), material, part, [c * x - n * s, n * x + c * s, z], turn);
      bar(0, s, slim, slim, frame, 'frame');
      bar(0, s, slim + rim, slim + rim, edge, 'edge');
      bar(0, 2 * s, slim * 0.66, slim * 0.66, back, 'back', depth);
      for (const end of [-1, 1]) { // the corners: a quarter of the side each way
        const x = end * (0.75 * s + bold / 4), length = s / 2 + bold / 2;
        bar(x, length, bold, bold, frame, 'frame');
        bar(x, length + rim, bold + rim, bold + rim, edge, 'edge');
        bar(x, length - bold * 0.7, bold * 0.34, bold * 1.06, core, 'core');
      }
      add(new THREE.BoxGeometry(slim * 0.5, slim * 0.5, depth), back, 'back', [c * s - n * s, n * s + c * s, depth / 2]);
    }
  }
  if (start) {
    // start/finish: a chequered banner across the top, two rows of six squares, as on the goggles
    const white = new THREE.MeshBasicMaterial({ color: 0xf3f3f2, side: THREE.DoubleSide, toneMapped: false });
    const black = new THREE.MeshBasicMaterial({ color: 0x181818, side: THREE.DoubleSide, toneMapped: false });
    const cell = s / 3, square = new THREE.PlaneGeometry(cell, 0.35);
    for (let row = 0; row < 2; row++) {
      for (let i = 0; i < 6; i++) {
        const piece = new THREE.Mesh(square, (i + row) % 2 ? black : white);
        piece.position.set(-s + (i + 0.5) * cell, s + 0.3 + (1 - row) * 0.35, 0);
        piece.userData.fixed = true;
        g.add(piece);
      }
    }
  }
  g.castShadow = true;
  return g;
}

/* create a ring mesh (torus) */
export function createRingMesh(radius: number, active: boolean): THREE.Mesh {
  const mat = new THREE.MeshStandardMaterial({
    color: tokenHex('target'), emissive: tokenHex('target'),
    emissiveIntensity: active ? 0.8 : 0.2,
    transparent: true, opacity: active ? 0.9 : 0.4,
    roughness: 0.2, metalness: 0.8,
  });
  return new THREE.Mesh(new THREE.TorusGeometry(radius, 0.15, 12, 32), mat);
}

/* drone model: a simple quad shape */
export function createDroneMesh(): THREE.Group {
  const g = new THREE.Group();
  const bodyMat = new THREE.MeshStandardMaterial({ color: 0x303030, roughness: 0.5, metalness: 0.8 });
  const armMat = new THREE.MeshStandardMaterial({ color: 0x404040, roughness: 0.6 });
  const propMat = new THREE.MeshStandardMaterial({ color: 0x202020, transparent: true, opacity: 0.6 });
  // body
  g.add(new THREE.Mesh(new THREE.BoxGeometry(0.3, 0.06, 0.15), bodyMat));
  // arms + props
  for (const [dx, dz] of [[0.15, 0.12], [0.15, -0.12], [-0.15, 0.12], [-0.15, -0.12]]) {
    const arm = new THREE.Mesh(new THREE.BoxGeometry(0.22, 0.03, 0.03), armMat);
    arm.position.set(dx * 0.6, 0, dz * 0.6);
    arm.rotation.y = Math.atan2(dz, dx);
    g.add(arm);
    const prop = new THREE.Mesh(new THREE.CylinderGeometry(0.08, 0.08, 0.005, 8), propMat);
    prop.position.set(dx, 0.04, dz);
    g.add(prop);
  }
  // LED (green front)
  const led = new THREE.Mesh(
    new THREE.SphereGeometry(0.015, 6, 4),
    new THREE.MeshStandardMaterial({ color: 0x00ff41, emissive: 0x00ff41, emissiveIntensity: 2 }),
  );
  led.position.set(0, 0, -0.14);
  g.add(led);
  return g;
}

