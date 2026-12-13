/* game state: ported from ghostgates_core.c — modes, gate passes, laps, challenges, scoring.
   works in NED metres (x=north, y=east, z=down). */

import {
  Gate, Ring, Vec3, vec3,
  Mode, RunState,
  PASS_SLACK, RING_R, RINGS_START,
  CH_RANGE, CH_MIN_H, CH_MAX_H, CD_SEC, MAX_LAPS, NHIST,
} from './types';

export interface GameEvents {
  beep?(n: number): void;
  say?(msg: string): void;
  sub?(msg: string, color: string): void;
  onRunFinish?(mode: Mode, score: number, pb: boolean): void;
  onGatePass?(index: number, off: number): void;
  onLap?(lap: number, time: number, pb: boolean): void;
  onRingPass?(count: number, bonus: number): void;
}

/** Another way to fly a course than round and round: an add-on's (src/addons/, the full version). The course file's
    "# route: point" line (Game.p2p) is kept either way; without the add-on every course is flown as a loop. */
export interface CourseRoute {
  lap: string;                                        // what a loop calls 'LAP'
  race: string;                                       // the race's name
  hint: string;                                       // how to time one go
  crossed(game: Game, i: number): void;               // gate i crossed, before its order is checked
  passed(game: Game, t: number, i: number): boolean;  // gate i (not the first) passed in order: true if that was all
  finish(game: Game): number;                         // the gate with the chequered banner
  behind(game: Game, i: number): boolean;             // flown already and not coming again
  leg(game: Game, i: number, dist: string): string | null; // the gate list's note for gate i, or null for a loop's
}
export const routes: { point?: CourseRoute } = {};

export class Game {
  gates: Gate[] = [];
  /** the course file says "# route: point" (flown from gate 1 to the last where an add-on does that, see routes) */
  p2p = false;
  mode = Mode.Free;
  run = RunState.Idle;
  raceLaps = 3;

  // race state
  next = 0;        // next gate to fly through
  lapOn = false;
  laps = 0;
  allDone = false;
  lapT0 = 0;
  lastLap = 0;
  best = 0;
  hist: number[] = [];
  rLap: number[] = [];
  splits: number[] = [];
  bestSplits: number[] = [];
  hasBestSplits = false;
  vmax = 0;
  speed = 0;

  // run timing
  runT0 = 0;
  cdT0 = 0;
  cdLast = -1;
  doneT = 0;
  score = 0;
  scorePb = false;

  // messages
  msg = '';
  msgT = -99;
  subMsg = '';
  subT = -99;
  subColor = '#fff';

  // challenges
  rings: Ring[] = [];
  ringsN = 0;
  ringsClock = 0;
  ringsSec = 99;
  ringFlashT = -99;
  chOrg = vec3();
  private lastT = 0;

  // personal bests
  pbRings = 0;
  pbRace: number[] = new Array(MAX_LAPS + 1).fill(0);

  // PRNG (matches ghostgates' xorshift for deterministic challenge placement)
  private rng = 0x9E3779B9;
  private frand(): number {
    this.rng ^= this.rng << 13; this.rng ^= this.rng >>> 17; this.rng ^= this.rng << 5;
    this.rng = this.rng >>> 0;
    return (this.rng >>> 8) / 16777216.0;
  }

  // drone position (set each frame before step)
  pos = vec3();
  prev = vec3();
  posOk = false;
  prevOk = false;
  fwd = vec3(1, 0, 0); // camera forward (NED)

  events: GameEvents = {};

  /** flown another way than a loop, by an add-on's route (one gate alone is always a loop) */
  get routed() { return Boolean(routes.point) && this.p2p && this.gates.length > 1; }
  /** the way back from the last gate to gate 1 is part of the course */
  get closes() { return !(routes.point && this.p2p) && this.gates.length > 2; }

  setGates(gates: Gate[], p2p = this.p2p) {
    this.gates = gates;
    this.p2p = p2p;
    this.raceReset(true);
  }

  addGate(g: Gate) {
    this.gates.push(g);
    this.raceReset(true);
  }

  removeGate(i: number) {
    this.gates.splice(i, 1);
    this.raceReset(true);
  }

  clearGates() {
    this.gates = [];
    this.raceReset(true);
  }

  // ---- mode & run control ----

  setMode(m: Mode, laps?: number) {
    this.runAbort(0, true);
    this.mode = m;
    if (m === Mode.Race && laps && laps > 0) this.raceLaps = Math.min(laps, MAX_LAPS);
    this.raceReset(false);
    this.hist = [];
    this.events.say?.(this.modeLabel());
  }

  modeLabel(): string {
    switch (this.mode) {
      case Mode.Free: return 'FREE FLY';
      case Mode.Train: return 'TRAINING';
      case Mode.Race: return this.routed ? routes.point!.race : `RACE ${this.raceLaps} LAP${this.raceLaps > 1 ? 'S' : ''}`;
      case Mode.Rings: return 'RINGS';
    }
  }

  startRun(t: number) {
    switch (this.mode) {
      case Mode.Free: this.events.say?.('FREE FLY'); return;
      case Mode.Train:
        this.raceReset(false);
        this.hist = [];
        this.vmax = 0;
        this.run = RunState.Go;
        this.runT0 = t;
        this.events.say?.('TRAINING');
        return;
      case Mode.Race:
        if (!this.gates.length) { this.events.say?.('NO GATES'); return; }
        break;
      default:
        if (!this.posOk) { this.events.say?.('NO GPS'); return; }
        break;
    }
    this.chOrg = { ...this.pos };
    if (this.mode === Mode.Rings) {
      this.ringPlace(this.rings[0] = {} as Ring, this.pos, this.fwdHdg(), true);
      this.ringPlace(this.rings[1] = {} as Ring, this.rings[0].pos, this.rings[0].hdg, false);
    }
    this.run = RunState.Count;
    this.cdT0 = t;
    this.cdLast = -1;
    this.msg = '';
  }

  runAbort(t: number, quiet = false) {
    if (this.run === RunState.Idle) return;
    this.run = RunState.Idle;
    if (this.mode === Mode.Race) this.raceReset(false);
    if (!quiet) this.events.say?.('STOPPED');
  }

  // ---- per-frame step (call after updating pos/prev/fwd/speed) ----

  step(t: number) {
    // countdown
    if (this.run === RunState.Count) {
      const k = Math.floor(t - this.cdT0);
      if (k !== this.cdLast && k < CD_SEC) this.events.beep?.(1);
      this.cdLast = k;
      if (t - this.cdT0 >= CD_SEC) this.runGo(t);
      return;
    }

    // modes step
    if (this.run === RunState.Go) {
      if (this.speed > this.vmax) this.vmax = this.speed;
      if (this.mode === Mode.Rings) this.ringsStep(t);
    }

    // gate passes
    if (this.gates.length && this.posOk && this.prevOk && this.raceLive()) {
      this.raceStep(t);
    }
  }

  // ---- internals ----

  private runGo(t: number) {
    this.run = RunState.Go;
    this.runT0 = t;
    this.vmax = 0;
    this.events.beep?.(2);
    switch (this.mode) {
      case Mode.Race: this.raceReset(false); this.rLap = []; break;
      case Mode.Rings: this.ringsClock = RINGS_START; this.ringsN = 0; this.ringsSec = 99; break;
    }
    this.msg = '';
    this.events.say?.('GO');
  }

  private runFinish(t: number, score: number) {
    this.run = RunState.Done;
    this.doneT = t;
    this.score = score;
    const pb = this.chalPb();
    if (this.mode === Mode.Rings) this.scorePb = score > 0 && (!pb || score > pb);
    else this.scorePb = !pb || pb <= 0 || score < pb;
    if (this.scorePb) this.setChalPb(score);
    this.events.beep?.(3);
    this.msg = '';
    this.events.onRunFinish?.(this.mode, score, this.scorePb);
  }

  private chalPb(): number {
    switch (this.mode) {
      case Mode.Rings: return this.pbRings;
      case Mode.Race: return this.pbRace[this.raceLaps] || 0;
      default: return 0;
    }
  }
  private setChalPb(v: number) {
    switch (this.mode) {
      case Mode.Rings: this.pbRings = v; break;
      case Mode.Race: this.pbRace[this.raceLaps] = v; break;
    }
  }

  private raceLive(): boolean {
    return this.mode === Mode.Free || this.mode === Mode.Train || (this.mode === Mode.Race && this.run === RunState.Go);
  }

  private raceReset(forgetBest: boolean) {
    this.next = 0;
    this.lapOn = false;
    this.laps = 0;
    this.allDone = false;
    this.lastLap = 0;
    if (forgetBest) {
      this.best = 0;
      this.hasBestSplits = false;
      this.pbRace.fill(0);
    }
  }

  private say(t: number, m: string) { this.msg = m; this.msgT = t; this.events.say?.(m); }
  private sub(t: number, col: string, m: string) { this.subMsg = m; this.subT = t; this.subColor = col; this.events.sub?.(m, col); }

  // ---- gate crossing (from ghostgates_core.c plane_crossed) ----

  private planeCrossed(c: Vec3, hd: number, hf: number, round: boolean): { crossed: boolean; off: number } {
    const nr = [Math.cos(hd), Math.sin(hd), 0];
    const rt = [-Math.sin(hd), Math.cos(hd), 0];
    const a = [this.prev.x - c.x, this.prev.y - c.y, this.prev.z - c.z];
    const b = [this.pos.x - c.x, this.pos.y - c.y, this.pos.z - c.z];
    const da = a[0] * nr[0] + a[1] * nr[1];
    const db = b[0] * nr[0] + b[1] * nr[1];
    if ((da > 0) === (db > 0) || Math.abs(da) > 6 || Math.abs(db) > 6) return { crossed: false, off: 0 };
    const u = da / (da - db);
    const x = [a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u, a[2] + (b[2] - a[2]) * u];
    const lat = x[0] * rt[0] + x[1] * rt[1];
    const up = -x[2];
    const off = Math.sqrt(lat * lat + up * up);
    if (round) return { crossed: off < hf + PASS_SLACK, off };
    return { crossed: Math.abs(lat) < hf + PASS_SLACK && Math.abs(up) < hf + PASS_SLACK, off };
  }

  private gateCrossed(i: number): { crossed: boolean; off: number } {
    const g = this.gates[i];
    return this.planeCrossed(g.pos, g.hdg, g.half, Boolean(g.ring));
  }

  private raceStep(t: number) {
    const ng = this.gates.length;
    for (let i = 0; i < ng; i++) {
      const { crossed, off } = this.gateCrossed(i);
      if (!crossed) continue;
      if (this.routed) routes.point!.crossed(this, i);
      if (i !== this.next) {
        if (ng > 1 && i !== (this.next - 1 + ng) % ng) {
          this.sub(t, '#ff4040', `MISSED GATE ${this.next + 1}`);
        }
        continue;
      }
      this.events.onGatePass?.(i, off);

      // split delta
      let split = 0;
      if (i > 0 && this.lapOn) {
        split = t - this.lapT0;
        this.splits[i] = split;
        if (this.hasBestSplits) {
          const dd = split - this.bestSplits[i];
          this.sub(t, dd > 0 ? '#ff5050' : '#40ff60', `${dd > 0 ? '+' : '-'}${Math.abs(dd).toFixed(1)}`);
        }
      }

      if (this.mode === Mode.Train) {
        const acc = off < 0.8 ? 'CENTRE' : `${off.toFixed(1)} M OFF`;
        if (!this.hasBestSplits || i === 0) this.sub(t, '#fff', acc);
        else this.subMsg += `   ${acc}`;
      }

      if (i === 0) {
        if (this.lapOn && (ng === 1 || this.allDone)) {
          if (this.lapDone(t)) return;
        } else {
          this.events.beep?.(1);
          if (this.mode === Mode.Race && !this.routed) this.say(t, `LAP 1/${this.raceLaps}`);
          else this.say(t, 'GO');
        }
        this.lapOn = true;
        this.lapT0 = t;
        this.allDone = ng === 1;
      } else if (this.routed && routes.point!.passed(this, t, i)) {
        return;
      } else {
        this.events.beep?.(1);
        if (i === ng - 1) this.allDone = true;
      }
      this.next = (i + 1) % ng;
      break;
    }
  }

  /** the lap (or one go of another route) is flown; true if that ended the race */
  lapDone(t: number): boolean {
    const lap = this.routed ? routes.point!.lap : 'LAP';
    this.lastLap = t - this.lapT0;
    this.laps++;
    const pb = this.best === 0 || this.lastLap < this.best;
    this.hist.unshift(this.lastLap);
    if (this.hist.length > NHIST) this.hist.pop();
    if (this.mode === Mode.Race) this.rLap.push(this.lastLap);
    if (pb) {
      this.best = this.lastLap;
      this.splits[0] = this.lastLap;
      this.bestSplits = [...this.splits];
      this.hasBestSplits = true;
      this.say(t, `BEST ${lap} ${this.fmtTime(this.lastLap)}`);
      this.events.beep?.(3);
    } else {
      this.say(t, `${lap} ${this.fmtTime(this.lastLap)}  +${this.fmtTime(this.lastLap - this.best)}`);
      this.events.beep?.(2);
    }
    this.events.onLap?.(this.laps, this.lastLap, pb);
    if (this.mode === Mode.Race && (this.routed || this.laps >= this.raceLaps)) {
      this.next = 0; this.lapOn = false;
      this.runFinish(t, t - this.runT0);
      return true;
    }
    if (this.mode === Mode.Train) this.vmax = 0;
    return false;
  }

  // ---- rings ----

  private ringPlace(r: Ring, from: Vec3, hdg0: number, first: boolean) {
    const turn = first ? 0 : (this.frand() * 2 - 1) * 0.9;
    const d = first ? 15 : 18 + 12 * this.frand();
    const ne = this.chPlace(from, hdg0 + turn, d, turn, CH_RANGE);
    const up = Math.max(CH_MIN_H, Math.min(CH_MAX_H, -from.z + (first ? 0 : (this.frand() * 2 - 1) * 4)));
    r.pos = vec3(ne[0], ne[1], -up);
    r.hdg = ne[2];
  }

  private ringsStep(t: number) {
    const dt = Math.min(0.2, t - (this.lastT || t));
    this.lastT = t;
    this.ringsClock -= dt;
    if (this.posOk && this.prevOk && this.rings[0]) {
      const { crossed, off } = this.planeCrossed(this.rings[0].pos, this.rings[0].hdg, RING_R, true);
      if (crossed) {
        this.ringsN++;
        const bonus = Math.max(1.5, 5.0 - 0.2 * this.ringsN);
        this.ringsClock += bonus;
        this.ringFlashT = t;
        this.sub(t, '#40ff60', `+${bonus.toFixed(1)} S`);
        this.events.beep?.(1);
        this.events.onRingPass?.(this.ringsN, bonus);
        this.rings[0] = this.rings[1];
        this.rings[1] = {} as Ring;
        this.ringPlace(this.rings[1], this.rings[0].pos, this.rings[0].hdg, false);
      }
    }
    const sec = Math.ceil(this.ringsClock);
    if (sec <= 3 && sec > 0 && sec !== this.ringsSec) this.events.beep?.(1);
    this.ringsSec = sec;
    if (this.ringsClock <= 0) { this.ringsClock = 0; this.runFinish(t, this.ringsN); }
  }

  // ---- helpers ----

  private fwdHdg(): number { return Math.atan2(this.fwd.y, this.fwd.x); }

  private chPlace(from: Vec3, h: number, d: number, turn: number, range: number): [number, number, number] {
    let n = from.x + d * Math.cos(h), e = from.y + d * Math.sin(h);
    const on = n - this.chOrg.x, oe = e - this.chOrg.y;
    if (on * on + oe * oe > range * range) {
      h = Math.atan2(this.chOrg.y - from.y, this.chOrg.x - from.x) + turn * 0.3;
      n = from.x + d * Math.cos(h);
      e = from.y + d * Math.sin(h);
    }
    return [n, e, h];
  }

  fmtTime(sec: number): string {
    if (sec < 0) sec = 0;
    const m = Math.floor(sec / 60);
    const s = sec - 60 * m;
    return `${m}:${s < 10 ? '0' : ''}${s.toFixed(1)}`;
  }

  countdown(t: number): number {
    if (this.run !== RunState.Count) return -1;
    return Math.max(0, CD_SEC - (t - this.cdT0));
  }

  resultTime(t: number): number {
    if (this.run !== RunState.Done) return -1;
    return t - this.doneT;
  }
}
