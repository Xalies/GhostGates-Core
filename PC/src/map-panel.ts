/* The track editor's Map section: find the field, choose the backdrop, and choose between a GPS course (its gates
   belong to places on the map) and one laid out from a Home Point, which can be moved. The location itself belongs to the course (main.ts keeps it
   with the gates, in the undo stack and in the saved and exported track). */

import * as THREE from 'three';
import { validGeo, type TrackGeo } from './core/course';
import { createMapBackdrop, MAP_ATTRIBUTION, type MapSource, type MapStatus } from './scene/map';

const SOURCE_KEY = 'ghostgates.mapSource';

export interface MapPanelHooks {
  /** the course's location now */
  geo(): TrackGeo | null;
  /** set a new location or kind of course (undoable) */
  setGeo(next: TrackGeo | null, message: string): void;
  /** a place was found: bring the map there */
  goTo(lat: number, lon: number, label: string): void;
  /** ask the editor for a click on the ground; null when cancelled */
  pickGround(prompt: string, done: (point: { north: number; east: number } | null) => void): void;
  cancelPick(): void;
  /** the Home Point moves to `point` and the gates stay where they are on the map */
  moveHomePoint(point: { north: number; east: number }): void;
  /** the backdrop was shown or hidden */
  mapShown(shown: boolean): void;
  message(text: string): void;
}

/** "52.1, -1.2", "52.1 -1.2" or a map link with "@52.1,-1.2" or "q=52.1,-1.2" in it */
export function parseCoordinates(text: string): { lat: number; lon: number } | null {
  const match = text.match(/@(-?\d+(?:\.\d+)?),\s*(-?\d+(?:\.\d+)?)/)
    ?? text.match(/[?&](?:q|ll|query|center)=(-?\d+(?:\.\d+)?)(?:,|%2C)\s*(-?\d+(?:\.\d+)?)/i)
    ?? text.trim().match(/^(-?\d+(?:\.\d+)?)\s*[,\s]\s*(-?\d+(?:\.\d+)?)$/);
  if (!match) return null;
  const lat = Number(match[1]), lon = Number(match[2]);
  return validGeo(lat, lon) ? { lat, lon } : null;
}

const fmt = (geo: { lat: number; lon: number }) => `${geo.lat.toFixed(5)}, ${geo.lon.toFixed(5)}`;

export function setupMapPanel(scene: THREE.Scene, hooks: MapPanelHooks) {
  const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
  const form = $<HTMLFormElement>('map-search-form');
  const search = $<HTMLInputElement>('map-search');
  const results = $('map-results');
  const status = $('map-status');
  const located = $('map-located');
  const clearButton = $<HTMLButtonElement>('btn-map-clear');
  const homePointButton = $<HTMLButtonElement>('btn-map-home');
  const kindButtons = [...document.querySelectorAll<HTMLButtonElement>('[data-course-kind]')];
  const modeNote = $('map-mode-note');
  const summary = $('map-summary');
  const attribution = $('map-attribution');
  const sourceButtons = [...document.querySelectorAll<HTMLButtonElement>('[data-map-source]')];
  const native = window.ghostgatesDesktop;

  let source = (localStorage.getItem(SOURCE_KEY) as MapSource | 'off' | null) ?? 'esri';
  if (!['esri', 'osm', 'off'].includes(source)) source = 'esri';
  let shownAt = '';
  let searching = false;
  let picking = false;

  const backdrop = createMapBackdrop(scene, showStatus);

  function showStatus(map: MapStatus = backdrop.status()) {
    const geo = hooks.geo();
    let text: string;
    if (!geo) {
      text = native?.mapSearch ? 'Find your field to design on a map.' : 'The map needs the desktop app.';
    } else if (source === 'off') {
      text = '';
    } else if (map.error && map.loaded === 0) {
      text = `No map: ${map.error}`;
    } else if (map.loaded + map.failed + map.missing < map.total) {
      text = 'Loading the map…';
    } else {
      // missing tiles are normal (no sharp imagery there) and covered by the coarse layer, so not worth a mention
      text = map.failed ? `Part of the map did not load: ${map.error}` : '';
    }
    if (status.textContent !== text) status.textContent = text;
  }

  /** bring the backdrop, the controls and the notes in line with the course's location */
  function update() {
    const geo = hooks.geo();
    for (const button of sourceButtons) button.setAttribute('aria-pressed', String(button.dataset.mapSource === source));
    located.hidden = clearButton.hidden = !geo;
    for (const button of kindButtons) button.setAttribute('aria-pressed', String((button.dataset.courseKind === 'gps') === Boolean(geo?.gps)));
    homePointButton.hidden = Boolean(geo?.gps);
    homePointButton.textContent = picking ? 'Cancel' : 'Move the Home Point';

    const want = geo && source !== 'off' ? `${source} ${geo.lat} ${geo.lon}` : '';
    if (want !== shownAt) {
      shownAt = want;
      if (want) backdrop.show(geo!.lat, geo!.lon, source as MapSource);
      else backdrop.hide();
      hooks.mapShown(Boolean(want));
    }
    attribution.hidden = !want;
    if (want) attribution.textContent = MAP_ATTRIBUTION[source as MapSource];

    summary.textContent = !geo ? '' : geo.gps ? 'GPS course' : 'Backdrop';
    modeNote.textContent = !geo ? '' : geo.gps ? 'The gates stay at these places on the map. Heights count from where you take off.'
      : 'The gates are laid out from where the drone stands. To match the map, put it on the Home Point facing north.';
    showStatus();
  }

  function goTo(lat: number, lon: number, label: string) {
    results.hidden = true;
    results.replaceChildren();
    search.value = '';
    hooks.goTo(lat, lon, label);
  }

  form.addEventListener('submit', event => {
    event.preventDefault();
    const text = search.value.trim();
    if (!text || searching) return;
    const coordinates = parseCoordinates(text);
    if (coordinates) return goTo(coordinates.lat, coordinates.lon, fmt(coordinates));
    if (!native?.mapSearch) return hooks.message('Searching needs the desktop app. Paste coordinates instead, e.g. 52.0406, -0.7594.');
    searching = true;
    status.textContent = 'Searching…';
    native.mapSearch(text).then(places => {
      results.replaceChildren(...places.map(place => {
        const row = document.createElement('li');
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'text-btn';
        button.textContent = place.name;
        button.addEventListener('click', () => goTo(place.lat, place.lon, place.name.split(',')[0]));
        row.append(button);
        return row;
      }));
      results.hidden = !places.length;
      if (!places.length) hooks.message('No places found. Try a town or postcode, or paste coordinates.');
      else if (places.length === 1) goTo(places[0].lat, places[0].lon, places[0].name.split(',')[0]);
    }).catch(error => {
      hooks.message(error instanceof Error ? error.message.replace(/^Error invoking remote method '[^']+': Error: /, '') : String(error));
    }).finally(() => {
      searching = false;
      showStatus();
    });
  });

  for (const button of sourceButtons) {
    button.addEventListener('click', () => {
      source = button.dataset.mapSource as MapSource | 'off';
      localStorage.setItem(SOURCE_KEY, source);
      update();
    });
  }

  homePointButton.addEventListener('click', () => {
    if (picking) { hooks.cancelPick(); return; }
    picking = true;
    update();
    hooks.pickGround('Click the new Home Point · Esc cancels', point => {
      picking = false;
      update();
      if (point) hooks.moveHomePoint(point);
    });
  });

  for (const button of kindButtons) {
    button.addEventListener('click', () => {
      const geo = hooks.geo(), gps = button.dataset.courseKind === 'gps';
      if (!geo || geo.gps === gps) return;
      hooks.cancelPick();
      hooks.setGeo({ ...geo, gps }, gps ? 'GPS course: the gates stay at their places on the map.' : 'The course is laid out from its Home Point.');
    });
  }

  clearButton.addEventListener('click', () => hooks.setGeo(null, 'Location removed. The gates are unchanged.'));

  update();
  return {
    update,
    /** a map is on screen */
    shown: () => shownAt !== '',
    /** slide the map under the course while it is dragged (setting the new location commits it) */
    drag: (north: number, east: number) => backdrop.setDrag(north, east),
    /** the view looks at `north`/`east` metres from the Home Point: the map loads round there */
    follow: (north: number, east: number) => backdrop.follow(north, east),
  };
}
