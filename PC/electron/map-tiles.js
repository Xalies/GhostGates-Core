/* Map tiles and place search for the track editor's backdrop. Both services are free and need no account,
   but their usage policies ask for an identifying User-Agent, local caching and light use, so the
   renderer goes through here rather than loading the images itself:
   - tiles are cached on disk for 30 days and fetched at most 4 at a time;
   - a place search runs only when asked, at most one a second (Nominatim's limit). */

import { mkdir, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';

const SOURCES = {
  osm: { url: (z, x, y) => `https://tile.openstreetmap.org/${z}/${x}/${y}.png`, maxZoom: 19, cache: 'osm' },
  // Where Esri has no imagery at a zoom it sends a grey "Map data not yet available" picture; blankTile=false
  // makes it answer 404 instead, so a missing tile can be filled from further out.
  esri: {
    url: (z, x, y) => `https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/${z}/${y}/${x}?blankTile=false`,
    maxZoom: 19,
    cache: 'esri-imagery',
  },
};
/** cache folders of earlier versions (the first Esri cache holds placeholder pictures) */
const OLD_CACHES = ['esri'];
const CACHE_DAYS = 30;
const PARALLEL = 4;
const SEARCH_GAP_MS = 1100;

export function createMapTiles({ cacheDir, version }) {
  const userAgent = `ghostgates-pc/${version} (FPV track editor)`;
  let running = 0;
  const waiting = [];
  let lastSearch = 0;
  let fetched = 0, cached = 0, failed = 0, missing = 0;
  for (const old of OLD_CACHES) {
    rm(join(cacheDir, old), { recursive: true, force: true })
      .catch(error => console.warn(`[map] could not remove the old cache ${old}: ${error.message}`));
  }

  async function slot(work) {
    if (running >= PARALLEL) await new Promise(resolve => waiting.push(resolve));
    running++;
    try { return await work(); } finally {
      running--;
      waiting.shift()?.();
    }
  }

  /** the tile's image, or null where the source has no imagery at this zoom */
  async function tile(source, z, x, y) {
    const spec = SOURCES[source];
    const n = 2 ** z;
    if (!spec || !Number.isInteger(z) || z < 1 || z > spec.maxZoom || !Number.isInteger(x) || !Number.isInteger(y) ||
        x < 0 || y < 0 || x >= n || y >= n) {
      throw new Error(`Bad tile ${source} ${z}/${x}/${y}.`);
    }
    const file = join(cacheDir, spec.cache, String(z), String(x), `${y}.img`);
    const none = `${file}.none`; // remembers a missing tile, so it is not asked for again
    const fresh = async path => {
      try { return Date.now() - (await stat(path)).mtimeMs < CACHE_DAYS * 86400_000; } catch { return false; }
    };
    if (await fresh(file)) {
      cached++;
      return new Uint8Array(await readFile(file));
    }
    if (await fresh(none)) return null;
    return slot(async () => {
      const url = spec.url(z, x, y);
      let response;
      try {
        response = await fetch(url, { headers: { 'User-Agent': userAgent } });
      } catch (error) {
        failed++;
        console.warn(`[map] ${source} ${z}/${x}/${y}: ${error.message}`);
        throw new Error('No connection to the map server.');
      }
      if (response.status === 404) {
        missing++;
        if (missing === 1 || missing % 25 === 0) console.log(`[map] ${missing} tiles have no imagery at their zoom (latest ${source} ${z}/${x}/${y})`);
        try {
          await mkdir(dirname(none), { recursive: true });
          await writeFile(none, '');
        } catch (error) {
          console.warn(`[map] could not cache ${none}: ${error.message}`);
        }
        return null;
      }
      if (!response.ok) {
        failed++;
        console.warn(`[map] ${source} ${z}/${x}/${y}: HTTP ${response.status}`);
        throw new Error(`The map server answered ${response.status}.`);
      }
      const data = new Uint8Array(await response.arrayBuffer());
      fetched++;
      if (fetched % 25 === 0) console.log(`[map] ${fetched} tiles downloaded, ${cached} from the cache, ${failed} failed`);
      try {
        await mkdir(dirname(file), { recursive: true });
        await writeFile(file, data);
      } catch (error) {
        console.warn(`[map] could not cache ${file}: ${error.message}`);
      }
      return data;
    });
  }

  /** places matching `query`, from OpenStreetMap's Nominatim */
  async function search(query) {
    const text = String(query ?? '').trim().slice(0, 200);
    if (!text) return [];
    const wait = lastSearch + SEARCH_GAP_MS - Date.now();
    if (wait > 0) await new Promise(resolve => setTimeout(resolve, wait));
    lastSearch = Date.now();
    const url = `https://nominatim.openstreetmap.org/search?format=jsonv2&limit=5&q=${encodeURIComponent(text)}`;
    let response;
    try {
      response = await fetch(url, { headers: { 'User-Agent': userAgent, 'Accept-Language': 'en' } });
    } catch (error) {
      console.warn(`[map] search failed: ${error.message}`);
      throw new Error('No connection to the place search.');
    }
    if (!response.ok) {
      console.warn(`[map] search: HTTP ${response.status}`);
      throw new Error(`The place search answered ${response.status}.`);
    }
    const results = (await response.json()).map(place => ({
      name: String(place.display_name ?? ''),
      lat: Number(place.lat),
      lon: Number(place.lon),
    })).filter(place => Number.isFinite(place.lat) && Number.isFinite(place.lon));
    console.log(`[map] search: ${results.length} result${results.length === 1 ? '' : 's'}`);
    return results;
  }

  return { tile, search };
}
