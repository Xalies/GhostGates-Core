/* The map under the field: OpenStreetMap or Esri satellite tiles, laid flat round the editor's Home Point.
   Tiles are placed with the same flat-earth conversion the goggles use for GPS (metres north = Δlat·R,
   metres east = Δlon·R·cos lat0), so a gate drawn over a tree sits where the goggles will put it.

   Tiles are loaded round wherever the view is (follow()), coarse ones further out and sharp ones near the
   middle, added as they come into range and dropped once well out of it. Moving the Home Point or
   dragging the map only slides the tiles already there. */

import * as THREE from 'three';

export type MapSource = 'esri' | 'osm';
export const MAP_ATTRIBUTION: Record<MapSource, string> = {
  esri: 'Imagery © Esri, Maxar, Earthstar Geographics, GIS User Community',
  osm: '© OpenStreetMap contributors',
};

const R = 6_371_000; // the goggles' Earth radius
const DEG = Math.PI / 180;
/** Layers round the view, coarse to sharp; each sharper one wins the depth test by a polygon offset.
    `fallback`: zooms further out to look for a tile the source does not have (the base layer only, so
    there is always something; a gap in a sharper layer shows the one below). */
const LAYERS = [
  { zoom: 17, radius: 650, offset: 0, fallback: 3 },
  { zoom: 18, radius: 300, offset: -4, fallback: 0 },
  { zoom: 19, radius: 130, offset: -8, fallback: 0 },
];
const MAP_Y = 0.02;
const KEEP = 1.5;          // a tile is dropped once this many radii from the view
const REFRESH_M = 15;      // the view moves this far before the tiles needed are worked out again
const IN_FLIGHT = 6;       // tile requests at once (the main process allows 4 to the server, the rest is cache)

const tileX = (lon: number, n: number) => Math.floor((lon + 180) / 360 * n);
const tileY = (lat: number, n: number) => Math.floor((1 - Math.asinh(Math.tan(lat * DEG)) / Math.PI) / 2 * n);
const tileLon = (x: number, n: number) => x / n * 360 - 180;
const tileLat = (y: number, n: number) => Math.atan(Math.sinh(Math.PI * (1 - 2 * y / n))) / DEG;

/** tiles drawn, failed (no connection, server error) and missing (no imagery there at any zoom tried) */
export interface MapStatus { loaded: number; failed: number; missing: number; total: number; error: string | null }

type TileMesh = THREE.Mesh<THREE.PlaneGeometry, THREE.MeshBasicMaterial>;
interface Tile {
  key: string; mesh: TileMesh; layer: number; z: number; x: number; y: number;
  north: number; east: number;            // centre, metres from the anchor
  state: 'queued' | 'loading' | 'loaded' | 'missing' | 'failed';
  alive: boolean;
}

export function createMapBackdrop(scene: THREE.Scene, onStatus: (status: MapStatus) => void) {
  const native = window.ghostgatesDesktop;
  const group = new THREE.Group();
  group.name = 'map';
  scene.add(group);
  const tiles = new Map<string, Tile>();
  let source: MapSource | null = null;
  /** tile positions are metres from the anchor; the group slides the anchor to where it is from the origin */
  let anchor = { lat: 0, lon: 0 };
  let origin = { lat: 0, lon: 0 };             // the field's origin (Home Point)
  const drag = { north: 0, east: 0 };          // the map pulled this far while dragging, not yet committed
  const view = { north: 0, east: 0 };          // where the view looks, metres from the origin
  let refreshedAt: { north: number; east: number; lat: number; lon: number } | null = null;
  let inFlight = 0;
  let lastError: string | null = null;
  let status: MapStatus = { loaded: 0, failed: 0, missing: 0, total: 0, error: null };

  function report() {
    const next: MapStatus = { loaded: 0, failed: 0, missing: 0, total: tiles.size, error: lastError };
    for (const tile of tiles.values()) {
      if (tile.state === 'loaded') next.loaded++;
      else if (tile.state === 'failed') next.failed++;
      else if (tile.state === 'missing') next.missing++;
    }
    if (next.loaded === status.loaded && next.failed === status.failed && next.missing === status.missing &&
        next.total === status.total && next.error === status.error) return;
    status = next;
    onStatus(status);
  }

  function remove(tile: Tile) {
    tile.alive = false;
    tiles.delete(tile.key);
    group.remove(tile.mesh);
    tile.mesh.geometry.dispose();
    tile.mesh.material.map?.dispose();
    tile.mesh.material.dispose();
  }

  function clear() {
    for (const tile of [...tiles.values()]) remove(tile);
    refreshedAt = null;
    lastError = null;
  }

  /** the anchor seen from the origin, plus any drag */
  function place() {
    const north = (anchor.lat - origin.lat) * DEG * R;
    const east = (anchor.lon - origin.lon) * DEG * R * Math.cos(origin.lat * DEG);
    group.position.set(east + drag.east, 0, -(north + drag.north));
  }

  /** where the view is, in metres from the anchor */
  function viewFromAnchor() {
    return {
      north: view.north + (origin.lat - anchor.lat) * DEG * R,
      east: view.east + (origin.lon - anchor.lon) * DEG * R * Math.cos(origin.lat * DEG),
    };
  }

  /** start the nearest queued tiles, coarse layers first */
  function pump() {
    if (inFlight >= IN_FLIGHT) return;
    const here = viewFromAnchor();
    const queued = [...tiles.values()].filter(tile => tile.state === 'queued');
    queued.sort((a, b) => a.layer - b.layer ||
      Math.hypot(a.north - here.north, a.east - here.east) - Math.hypot(b.north - here.north, b.east - here.east));
    for (const tile of queued) {
      if (inFlight >= IN_FLIGHT) break;
      inFlight++;
      tile.state = 'loading';
      void load(tile).finally(() => { inFlight--; report(); pump(); });
    }
  }

  async function load(tile: Tile) {
    const spec = LAYERS[tile.layer];
    try {
      let bytes: Uint8Array | null = null;
      let up = 0;
      for (; up <= spec.fallback; up++) {
        bytes = await native!.mapTile!(source!, tile.z - up, tile.x >> up, tile.y >> up);
        if (!tile.alive) return;
        if (bytes) break;
      }
      if (!bytes) { tile.state = 'missing'; return; }
      const url = URL.createObjectURL(new Blob([bytes as Uint8Array<ArrayBuffer>]));
      const image = new Image();
      image.src = url;
      try { await image.decode(); } finally { URL.revokeObjectURL(url); }
      if (!tile.alive) return;
      const texture = new THREE.Texture(image);
      texture.colorSpace = THREE.SRGBColorSpace;
      texture.anisotropy = 8;
      if (up > 0) {
        // this tile is one of 4^up in the parent: show just its part (v = 1 is the image's top)
        const part = 1 / 2 ** up, mask = 2 ** up - 1;
        texture.repeat.set(part, part);
        texture.offset.set((tile.x & mask) * part, 1 - ((tile.y & mask) + 1) * part);
      }
      texture.needsUpdate = true;
      tile.mesh.material.map = texture;
      tile.mesh.material.needsUpdate = true;
      tile.mesh.visible = true;
      tile.state = 'loaded';
    } catch (error) {
      if (!tile.alive) return;
      tile.state = 'failed';
      lastError = error instanceof Error ? error.message.replace(/^Error invoking remote method '[^']+': Error: /, '') : String(error);
    }
  }

  /** add the tiles the view needs and drop the ones well out of range */
  function refresh() {
    if (!source) return;
    const lat = origin.lat + view.north / R / DEG;
    const lon = origin.lon + view.east / (R * Math.cos(origin.lat * DEG)) / DEG;
    refreshedAt = { north: view.north, east: view.east, lat, lon };
    const cosAnchor = Math.cos(anchor.lat * DEG);
    const north = (latDeg: number) => (latDeg - anchor.lat) * DEG * R;
    const east = (lonDeg: number) => (lonDeg - anchor.lon) * DEG * R * cosAnchor;
    const here = { north: north(lat), east: east(lon) };
    let added = 0;
    LAYERS.forEach((layer, index) => {
      const n = 2 ** layer.zoom;
      const dLat = layer.radius / R / DEG, dLon = layer.radius / (R * Math.cos(lat * DEG)) / DEG;
      const x0 = tileX(lon - dLon, n), x1 = tileX(lon + dLon, n);
      const y0 = tileY(lat + dLat, n), y1 = tileY(lat - dLat, n);
      for (let y = y0; y <= y1; y++) {
        for (let x = x0; x <= x1; x++) {
          const key = `${layer.zoom}/${x}/${y}`;
          if (tiles.has(key)) continue;
          const top = north(tileLat(y, n)), bottom = north(tileLat(y + 1, n));
          const left = east(tileLon(x, n)), right = east(tileLon(x + 1, n));
          const mesh: TileMesh = new THREE.Mesh(new THREE.PlaneGeometry(right - left, top - bottom),
            new THREE.MeshBasicMaterial({
              toneMapped: false,
              polygonOffset: layer.offset !== 0, polygonOffsetFactor: layer.offset / 4, polygonOffsetUnits: layer.offset,
            }));
          mesh.rotation.x = -Math.PI / 2;  // the plane's +Y (the image's top) points north, -Z in the scene
          mesh.position.set((left + right) / 2, MAP_Y, -(top + bottom) / 2);
          mesh.visible = false;            // shows when its image arrives
          group.add(mesh);
          tiles.set(key, {
            key, mesh, layer: index, z: layer.zoom, x, y,
            north: (top + bottom) / 2, east: (left + right) / 2, state: 'queued', alive: true,
          });
          added++;
        }
      }
    });
    let dropped = 0;
    for (const tile of [...tiles.values()]) {
      const reach = LAYERS[tile.layer].radius * KEEP;
      if (Math.hypot(tile.north - here.north, tile.east - here.east) > reach) { remove(tile); dropped++; }
    }
    if (added || dropped) console.info(`[map] ${source} round ${lat.toFixed(5)}, ${lon.toFixed(5)}: +${added} -${dropped} tiles, ${tiles.size} kept`);
    report();
    pump();
  }

  return {
    /** lay the map out with (lat, lon) in degrees at the field's origin */
    show(lat: number, lon: number, next: MapSource) {
      if (!native?.mapTile) {
        lastError = 'The map needs the desktop app.';
        report();
        return;
      }
      if (next !== source) {
        clear();
        source = next;
        anchor = { lat, lon };
      }
      origin = { lat, lon };
      drag.north = drag.east = 0;
      place();
      refresh();
    },
    hide() {
      clear();
      source = null;
      report();
    },
    /** the view looks at `north`/`east` metres from the Home Point: load the map round there */
    follow(north: number, east: number) {
      view.north = north;
      view.east = east;
      if (source && (!refreshedAt || Math.hypot(north - refreshedAt.north, east - refreshedAt.east) > REFRESH_M)) refresh();
    },
    /** slide the map `north`/`east` metres from where it is, live while dragging (show() commits it) */
    setDrag(north: number, east: number) {
      drag.north = north;
      drag.east = east;
      place();
    },
    status: () => status,
  };
}
