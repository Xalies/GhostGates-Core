import { DEFAULT_GATE_COLOR, GATE_COLORS, MAX_GATES, type Gate } from './types';

export const VARIANT_LEVELS = ['Easy', 'Normal', 'Ace'] as const;
export type VariantLevel = typeof VARIANT_LEVELS[number];

// Width and height variation in metres. Grade is the maximum rise per metre along a straight.
const profiles = {
  Easy:   { min: 7, max: 10, amplitude: 1.5, grade: 0.07, rings: 0.2 },
  Normal: { min: 5, max:  7, amplitude: 4,   grade: 0.15, rings: 0.5 },
  Ace:    { min: 3, max:  5, amplitude: 6,   grade: 0.24, rings: 0.8 },
};
const colours = ['Green', 'Yellow', 'Orange', 'Red'].map(name => GATE_COLORS.find(c => c.name === name)!.value);
const clamp = (n: number, low = 0, high = 1) => Math.min(high, Math.max(low, n));
const tightness = (distance: number) => clamp((45 - distance) / (45 - 8));

/** Use horizontal distances throughout. A tall gate should not make its own approach look longer. */
function layout(gates: readonly Gate[], closes: boolean) {
  const n = gates.length;
  let length = 0;
  const legs = gates.map(({ pos }, i) => {
    const at = length;
    if (!closes && i === n - 1) return { at, distance: 0, bearing: 0 };
    const next = gates[(i + 1) % n].pos;
    const dx = next.x - pos.x, dy = next.y - pos.y;
    const distance = Math.hypot(dx, dy);
    if (distance < 0.01 || !Number.isFinite(distance)) {
      throw new Error(`Move gates ${i + 1} and ${(i + 1) % n + 1} apart on the map first.`);
    }
    length += distance;
    return { at, distance, bearing: Math.atan2(dy, dx) };
  });
  const corners = gates.map((g, i) => {
    const prev = (i + n - 1) % n;
    const incoming = legs[prev], outgoing = legs[i];
    const turn = incoming.distance && outgoing.distance
      ? clamp(Math.acos(Math.cos(outgoing.bearing - incoming.bearing)) / (2 * Math.PI / 3)) : 0;
    // Crossing either face counts. A straight approach can be parallel or antiparallel to the heading.
    const angle = (incoming.distance ? incoming : outgoing).bearing - g.hdg;
    const alignment = Math.acos(Math.abs(Math.cos(angle))) / (Math.PI / 2);
    const distance = Math.min(incoming.distance || Infinity, outgoing.distance || Infinity);
    const pressure = 0.55 * turn + 0.3 * tightness(distance) + 0.15 * alignment;
    return { prev, turn, alignment, pressure };
  });
  return { legs, length, corners };
}

/** Pick each centre as close to its target as possible while leaving every remaining gate reachable.
 * The cumulative climb budget measures how far apart two heights may be. On a loop both ways round
 * have to work. All bounds and budgets here are integer decimetres, as written to the course file. */
function fitHeights(targets: number[], ranges: { low: number; high: number }[], budgets: number[], closes: boolean) {
  let total = 0;
  const offsets = budgets.map(budget => { const at = total; total += budget; return at; });
  return targets.map((target, i) => {
    let { low, high } = ranges[i];
    for (let j = 0; j < ranges.length; j++) {
      const gap = Math.abs(offsets[i] - offsets[j]);
      const reach = closes ? Math.min(gap, total - gap) : gap;
      low = Math.max(low, ranges[j].low - reach);
      high = Math.min(high, ranges[j].high + reach);
    }
    const height = clamp(target, low, high);
    ranges[i] = { low: height, high: height };
    return height / 10;
  });
}

/** Generate three independent courses without changing any gate's map position or heading. */
export function generateVariants(gates: readonly Gate[], closes: boolean, bounds = { floor: 0, ceiling: 61 }):
    { level: VariantLevel; gates: Gate[] }[] {
  const n = gates.length;
  if (n < 2) throw new Error('Place at least two gates to create variants.');
  if (n > MAX_GATES) throw new Error(`A course can have up to ${MAX_GATES} gates.`);
  if (gates.some(g => ![g.pos.x, g.pos.y, g.pos.z, g.hdg, g.half].every(Number.isFinite) || g.half <= 0)) {
    throw new Error('Check the gate positions, sizes and headings before creating variants.');
  }
  const floor = Math.max(0, Math.ceil(bounds.floor * 10));
  const ceiling = Math.min(610, Math.floor(bounds.ceiling * 10));
  // Even tenths leave room for a centre that is itself a whole tenth of a metre.
  const room = 2 * Math.floor((ceiling - floor) / 2);
  if (!Number.isFinite(room) || room < 30) throw new Error('Leave at least 3 m between the floor and ceiling for race gates.');
  const { legs, length, corners } = layout(gates, closes);
  // Give the easiest approaches rings first, keeping the start square where possible.
  const rank = corners.map(({ pressure }, i) => ({ i, rank: i === 0 ? 2 : pressure }))
    .sort((a, b) => a.rank - b.rank || a.i - b.i);
  // One flowing rise and fall per ~250 m. An open finish need not return to the start height.
  const cycles = Math.max(1, Math.min(Math.round(length / 250), Math.floor((n - 1) / 3)));
  const radians = closes && n > 2 ? 2 * Math.PI * cycles : Math.PI * (2 * cycles - 0.5);
  return VARIANT_LEVELS.map(level => {
    const profile = profiles[level];
    // Keep short tracks distinct even in a corridor that only fits the minimum gate size.
    const ringCount = n === 3 ? VARIANT_LEVELS.indexOf(level) : Math.round(n * profile.rings);
    const rings = new Set(rank.slice(0, ringCount).map(r => r.i));
    const sizes = corners.map(({ pressure }, i) => {
      const width = profile.min + (profile.max - profile.min) * clamp(pressure + (i === 0 ? 0.25 : 0));
      return Math.min(room, Math.round(width * 10));
    });
    const ranges = sizes.map(size => ({ low: floor + Math.ceil(size / 2), high: ceiling - Math.ceil(size / 2) }));
    const budgets = legs.map(({ distance }, i) => {
      const pressure = Math.max(corners[i].pressure, corners[(i + 1) % n].pressure);
      return Math.floor(distance * 10 * profile.grade * (1 - 0.55 * pressure));
    });
    const targets = gates.map((g, i) => {
      const base = clamp(-g.pos.z * 10, ranges[i].low, ranges[i].high);
      return Math.round(base + 10 * profile.amplitude * Math.sin(radians * legs[i].at / length));
    });
    const heights = fitHeights(targets, ranges, budgets, closes);
    const result: Gate[] = gates.map((g, i) => ({
      pos: { ...g.pos, z: -heights[i] }, hdg: g.hdg, half: sizes[i] / 20, ...(rings.has(i) ? { ring: true } : {}),
    }));

    // Score the finished manoeuvre on the same scale for all three courses. A nearby bend on
    // departure from the previous gate can still dominate the approach to an otherwise straight gate.
    for (const [i, gate] of result.entries()) {
      const { prev, turn, alignment } = corners[i];
      const distance = legs[prev].distance;
      const short = distance ? tightness(distance) : 0;
      const grade = distance ? clamp(Math.abs(heights[i] - heights[prev]) / (distance * 0.16)) : 0;
      const bend = Math.max(turn, corners[prev].turn * short);
      const precision = clamp((10 - gate.half * 2) / 7);
      const score = 30 * bend + 20 * short + 20 * grade + 15 * precision + 10 * alignment + (gate.ring ? 5 : 0);
      const colour = colours[Math.min(3, Math.floor(score / 25))];
      if (colour !== DEFAULT_GATE_COLOR) gate.color = colour;
    }
    return { level, gates: result };
  });
}
