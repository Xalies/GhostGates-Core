// The course library: every course the pilot designs, each with a title, kept in localStorage.
// Each course is stored as its track file (serializeCourse: "# name:", "# gps:"/"# map:", gate lines), so a
// course is exactly what Save file writes and what the phone and the goggles read.
//
// Sync with the phone (merge): a course is known by its title. Each one has the time of its last change, and a
// deleted one leaves its title and time; on both sides the newest wins. What a sync overwrites or deletes is
// kept for undoSync. The phone's half is CourseLibrary.java.

const LIBRARY_KEY = 'ghostgates.courses';
// before the library, the app kept one course and its title here (read once, to carry them over)
const OLD_COURSE_KEY = 'ghostgates.course';
const OLD_NAME_KEY = 'ghostgates.trackName';

/** `changed`: ms since 1970; 0 for one that never had gates */
export interface CourseEntry { id: string; name: string; text: string; changed: number }
export interface DeletedCourse { name: string; at: number }
interface Stored {
  courses: CourseEntry[];
  current: string;
  deleted: DeletedCourse[];                       // newest last
  replaced: { name: string; text: string }[][];   // what each sync wrote over or deleted, newest last
}
/** what a phone sent: courses that are new or newer there, and the ones deleted there */
export interface PhoneChanges { courses: { name: string; text: string; changed: number }[]; deleted: DeletedCourse[] }
export interface MergeResult { added: string[]; updated: string[]; deleted: string[]; currentTouched: boolean }
/** one sync can come in several messages: those this close together (ms) are undone together */
const ONE_SYNC = 3000;

export const MAX_TITLE = 40;
const KEEP_DELETED = 200;
const KEEP_REPLACED = 20;
/** for a course from before changes were timed: older than any real change, newer than the phone's untimed ones */
const UNTIMED = 2;

const newId = () => `${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 7)}`;
const cleanTitle = (name: string) => name.replace(/[\r\n]/g, ' ').trim().slice(0, MAX_TITLE).trim();
const same = (a: string, b: string) => a.toLowerCase() === b.toLowerCase();
export const hasGates = (text: string) => text.split('\n').some(line => line.split('#', 1)[0].trim());

export function createCourseLibrary() {
  let data = load();
  let lastKept = 0;

  function load(): Stored {
    try {
      const parsed = JSON.parse(localStorage.getItem(LIBRARY_KEY) ?? 'null') as Partial<Stored> | null;
      if (parsed && Array.isArray(parsed.courses) && parsed.courses.length) {
        const courses = parsed.courses.filter(c => c && typeof c.id === 'string' && typeof c.text === 'string')
          .map(c => ({ id: c.id, name: cleanTitle(String(c.name ?? '')) || 'My track', text: c.text,
            changed: Number.isFinite(c.changed) ? c.changed : hasGates(c.text) ? UNTIMED : 0 }));
        const deleted = (Array.isArray(parsed.deleted) ? parsed.deleted : []).filter(d => d && d.name && Number.isFinite(d.at));
        const replaced = (Array.isArray(parsed.replaced) ? parsed.replaced : []).filter(Array.isArray);
        if (courses.length) {
          const current = courses.find(c => c.id === parsed.current) ?? courses[0];
          return { courses, current: current.id, deleted, replaced };
        }
      }
    } catch { /* a damaged library starts again from the old single course */ }
    const text = localStorage.getItem(OLD_COURSE_KEY) ?? '';
    const first: CourseEntry = {
      id: newId(),
      name: cleanTitle(localStorage.getItem(OLD_NAME_KEY) ?? '') || 'My track',
      text,
      changed: hasGates(text) ? UNTIMED : 0,
    };
    return { courses: [first], current: first.id, deleted: [], replaced: [] };
  }

  function save() { localStorage.setItem(LIBRARY_KEY, JSON.stringify(data)); }

  /** a title no other course has (ignoring case): "Field", "Field 2", ... */
  function uniqueTitle(want: string, except?: string): string {
    const base = cleanTitle(want) || 'My track';
    const taken = (t: string) => data.courses.some(c => c.id !== except && same(c.name, t));
    if (!taken(base)) return base;
    for (let i = 2; ; i++) {
      const suffix = ` ${i}`;
      const t = base.slice(0, MAX_TITLE - suffix.length).trim() + suffix;
      if (!taken(t)) return t;
    }
  }

  const titled = (title: string) => data.courses.find(c => same(c.name, title));
  const deletedAt = (title: string) => data.deleted.find(d => same(d.name, title))?.at ?? 0;
  /** the time for a change made here: now, and in any case after what it changes (clocks differ a little) */
  const after = (before: number) => Math.max(Date.now(), before + 1);

  function markDeleted(name: string, at: number) {
    data.deleted = [...data.deleted.filter(d => !same(d.name, name)), { name, at }].slice(-KEEP_DELETED);
  }

  function remove(gone: CourseEntry, at: number) {
    markDeleted(gone.name, at);
    data.courses = data.courses.filter(c => c.id !== gone.id);
    // the library always keeps one (an empty one if this was the last)
    if (!data.courses.length) data.courses.push({ id: newId(), name: 'My track', text: '', changed: 0 });
    if (data.current === gone.id) data.current = list()[0].id;
  }

  const list = (): readonly CourseEntry[] => [...data.courses].sort((a, b) => a.name.localeCompare(b.name, undefined, { sensitivity: 'base' }));
  const current = () => data.courses.find(c => c.id === data.current) ?? data.courses[0];
  save();

  return {
    list,
    current,
    /** the current course's track file changed (the editor saves on every change) */
    setText(text: string) {
      const c = current();
      if (c.text === text) return;
      if (hasGates(text) || hasGates(c.text)) c.changed = after(c.changed);
      c.text = text;
      save();
    },
    /** rename the current course; returns the title it got (titles are unique) */
    rename(name: string): string {
      const c = current(), before = c.name;
      c.name = uniqueTitle(name, c.id);
      if (c.name === before) return before;
      const at = after(c.changed);
      if (!same(before, c.name)) markDeleted(before, at); // elsewhere it is a new course, and the old title is gone
      if (hasGates(c.text)) c.changed = Math.max(at, deletedAt(c.name) + 1);
      save();
      return c.name;
    },
    /** titles that are gone from here (one in use again is not) */
    deleted: (): DeletedCourse[] => data.deleted.filter(d => !titled(d.name)),
    select(id: string): CourseEntry | undefined {
      if (!data.courses.some(c => c.id === id)) return undefined;
      data.current = id; save(); return current();
    },
    /** a new course (empty, a copy, or a file opened); it becomes the current one */
    add(name: string, text: string): CourseEntry {
      const title = uniqueTitle(name);
      const c = { id: newId(), name: title, text, changed: hasGates(text) ? after(deletedAt(title)) : 0 };
      data.courses.push(c);
      data.current = c.id;
      save();
      return c;
    },
    /** delete the current course */
    removeCurrent(): CourseEntry {
      remove(current(), after(current().changed));
      save();
      return current();
    },
    /** take over what is newer on the phone. The texts must be checked and written by serializeCourse already. */
    merge(phone: PhoneChanges): MergeResult {
      const result: MergeResult = { added: [], updated: [], deleted: [], currentTouched: false };
      const kept: { name: string; text: string }[] = [];
      for (const { name, at } of phone.deleted) {
        const c = titled(name);
        if (!c || at <= c.changed) continue;
        if (hasGates(c.text)) kept.push({ name: c.name, text: c.text });
        if (c.id === data.current) result.currentTouched = true;
        remove(c, at);
        result.deleted.push(c.name);
      }
      for (const { name, text, changed } of phone.courses) {
        const title = cleanTitle(name);
        if (!title || !hasGates(text)) continue;
        const c = titled(title);
        if (!c) {
          if (deletedAt(title) >= changed) continue;
          data.courses.push({ id: newId(), name: title, text, changed });
          result.added.push(title);
        } else if (changed > c.changed) {
          if (c.text !== text) {
            if (hasGates(c.text)) kept.push({ name: c.name, text: c.text });
            if (c.id === data.current) result.currentTouched = true;
            c.text = text;
            c.name = title;
            result.updated.push(title);
          }
          c.changed = changed;
        }
      }
      if (kept.length) {
        if (Date.now() - lastKept < ONE_SYNC && data.replaced.length) data.replaced[data.replaced.length - 1].push(...kept);
        else data.replaced = [...data.replaced, kept].slice(-KEEP_REPLACED);
        lastKept = Date.now();
      }
      save();
      return result;
    },
    canUndoSync: () => data.replaced.length > 0,
    /** bring back what the last sync wrote over or deleted here (the phone takes it over too, as it is newest now);
        again: one sync earlier. Returns the titles */
    undoSync(): string[] {
      const batch = data.replaced.pop() ?? [];
      lastKept = 0;
      for (const { name, text } of [...batch].reverse()) { // oldest last, should one course be in it twice
        const c = titled(name), changed = after(Math.max(c?.changed ?? 0, deletedAt(name)));
        if (c) { c.text = text; c.changed = changed; } else data.courses.push({ id: newId(), name, text, changed });
      }
      save();
      return [...new Set(batch.map(b => b.name))];
    },
  };
}
export type CourseLibrary = ReturnType<typeof createCourseLibrary>;
