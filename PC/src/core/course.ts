import { Gate, vec3, DEFAULT_GATE_COLOR, GATE_HALF, MAX_GATES } from './types';

const EARTH_RADIUS = 6_371_000;

/** how the course-file lines an add-on owns start ("# feature "): kept with the course as they are (see AddonApp.courseLines);
    without the add-on there are none, and such lines are left out */
export const courseLinePrefixes: string[] = [];
const ownedLine = (line: string) => courseLinePrefixes.some(prefix => line.startsWith(prefix));

export function parseCourse(text: string): Gate[] {
  const gates: Gate[] = [];
  let origin: { lat: number; lon: number } | undefined;
  let usesNed: boolean | undefined;
  for (const [index, raw] of text.split('\n').entries()) {
    const line = raw.split('#', 1)[0].trim();
    if (!line) continue;
    // "#RRGGBB" at the end is the gate's colour; older versions read it as a comment
    const color = raw.match(/#([0-9a-f]{6})\s*$/i)?.[1];
    const fields = line.split(/\s+/);
    // a ring has the word "ring" after its size
    const ring = fields.length > 1 && fields[fields.length - 1].toLowerCase() === 'ring';
    if (ring) fields.pop();
    const isNed = fields[0] === 'N';
    const values = (isNed ? fields.slice(1) : fields).map(Number);
    if (values.length < 4 || values.length > 5 || values.some(value => !Number.isFinite(value))) {
      throw new Error(`Invalid gate on line ${index + 1}.`);
    }
    if (usesNed !== undefined && isNed !== usesNed) throw new Error('Use one coordinate format per course.');
    usesNed = isNed;
    if (gates.length === MAX_GATES) throw new Error(`A course can have up to ${MAX_GATES} gates.`);

    let [north, east, up, heading, size = GATE_HALF * 2] = values;
    if (!isNed) {
      if (Math.abs(north) > Math.PI / 2 || Math.abs(east) > Math.PI) {
        throw new Error(`Expected GPS coordinates in radians on line ${index + 1}.`);
      }
      // The goggles file has no origin. Place gate 1 at the simulator origin.
      origin ??= { lat: north, lon: east };
      const deltaLon = ((east - origin.lon + 3 * Math.PI) % (2 * Math.PI)) - Math.PI;
      north = (north - origin.lat) * EARTH_RADIUS;
      east = deltaLon * EARTH_RADIUS * Math.cos(origin.lat);
      if (size <= 1 || size >= 30) size = GATE_HALF * 2; // match the goggles loader
    }
    if (size <= 0) throw new Error(`Gate size must be positive on line ${index + 1}.`);
    gates.push({ pos: vec3(north, east, -up), hdg: heading * Math.PI / 180, half: size / 2, ...(ring ? { ring: true } : {}),
      ...(color && parseInt(color, 16) !== DEFAULT_GATE_COLOR ? { color: parseInt(color, 16) } : {}) });
  }
  return gates;
}

/** Where the point the gates are measured from is on Earth (degrees). With `gps`, the goggles put the gates at
    their real places and the point itself means nothing to the pilot; without, it is the Home Point and the
    location only positions the map backdrop. */
export interface TrackGeo { lat: number; lon: number; gps: boolean }

export const validGeo = (lat: number, lon: number) =>
  Number.isFinite(lat) && Number.isFinite(lon) && Math.abs(lat) <= 85 && Math.abs(lon) <= 180;

/** A course file with its name, location and route (p2p: flown once from gate 1 to the last gate, not as a loop). A goggles course (GPS radians) is a GPS course measured from gate 1. */
export function parseCourseFile(text: string): { gates: Gate[]; name?: string; geo?: TrackGeo; p2p: boolean; extra: string[] } {
  const gates = parseCourse(text);
  const name = text.match(/^# name: (.+)$/m)?.[1].trim();
  let geo: TrackGeo | undefined;
  const tagged = text.match(/^# (map|gps): (\S+) (\S+)/m);
  if (tagged && validGeo(Number(tagged[2]), Number(tagged[3]))) {
    geo = { lat: Number(tagged[2]), lon: Number(tagged[3]), gps: tagged[1] === 'gps' };
  } else {
    const first = text.split('\n').map(line => line.split('#', 1)[0].trim()).find(Boolean);
    const fields = first?.split(/\s+/).map(Number);
    if (first && !first.startsWith('N') && fields && fields.length >= 4) {
      const lat = fields[0] * 180 / Math.PI, lon = fields[1] * 180 / Math.PI;
      if (validGeo(lat, lon)) geo = { lat, lon, gps: true };
    }
  }
  const extra = text.split('\n').map(line => line.trim()).filter(ownedLine);
  return { gates, name, geo, p2p: /^# route: point\s*$/m.test(text), extra };
}

export function serializeCourse(gates: Gate[], name?: string, geo?: TrackGeo | null, p2p = false, extra: string[] = []): string {
  let out = '# ghostgates-pc course: north east up(m) heading(deg) size(m) [ring] [#RRGGBB]\n';
  if (name) out += `# name: ${name.replace(/[\r\n]/g, ' ')}\n`;
  if (p2p) out += '# route: point\n'; // older versions skip this line and fly a loop
  // "# gps:" tells the goggles to put the gates at their places on the map; "# map:" is only for the editor
  if (geo) out += `# ${geo.gps ? 'gps' : 'map'}: ${geo.lat.toFixed(7)} ${geo.lon.toFixed(7)}\n`;
  for (const line of extra) if (ownedLine(line)) out += `${line.replace(/[\r\n]/g, ' ')}\n`;
  for (const g of gates) {
    const color = g.color === undefined || g.color === DEFAULT_GATE_COLOR ? '' : ` #${g.color.toString(16).padStart(6, '0').toUpperCase()}`;
    out += `N ${g.pos.x.toFixed(2)} ${g.pos.y.toFixed(2)} ${(-g.pos.z).toFixed(1)} ${(g.hdg * 180 / Math.PI).toFixed(1)} ${(2 * g.half).toFixed(1)}${g.ring ? ' ring' : ''}${color}\n`;
  }
  return out;
}
