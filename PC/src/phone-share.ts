import type { TrackShareInfo } from './desktop';
import type { DeletedCourse, MergeResult, PhoneChanges } from './course-library';

export interface SharedCourse { name: string; text: string; gates: number; changed: number }
export interface SharedCourses { current: SharedCourse; all: SharedCourse[]; deleted: DeletedCourse[] }

const MAX_FROM_PHONE = 500; // courses in one message: far more than anyone has

/** what a phone sends (track-share.js): "# deleted: <ms> <title>" lines, then "@@ <title>", "# changed: <ms>" and
    its track file for each course */
export function readPhoneChanges(text: string): PhoneChanges {
  const [head, ...parts] = text.replace(/\r/g, '').split(/^@@ /m);
  const deleted = [...head.matchAll(/^# deleted: (\d+) (.+)$/gm)].map(m => ({ name: m[2].trim(), at: Number(m[1]) }));
  const courses = parts.slice(0, MAX_FROM_PHONE).map(part => {
    const end = part.indexOf('\n');
    return { name: part.slice(0, end).trim(), text: part.slice(end + 1), changed: Number(part.match(/^# changed: (\d+)$/m)?.[1] ?? 0) };
  });
  return { courses, deleted };
}

/** The Sync with phone screen. A phone on the Wi-Fi can sync from open() to close(), which is while the screen
    shows: it gets every course and the titles deleted here, and sends back what is newer there (`merge`). */
export function setupPhoneShare(hooks: {
  courses(): SharedCourses;
  merge(changes: PhoneChanges): MergeResult;
  canUndo(): boolean;
  undo(): string[];
}) {
  const native = window.ghostgatesDesktop;
  const card = document.getElementById('share-card')!;
  const state = document.getElementById('share-state')!;
  const detail = document.getElementById('share-detail')!;
  const steps = document.getElementById('share-steps')!;
  const address = document.getElementById('share-address')!;
  const list = document.getElementById('share-courses')!;
  const undoButton = document.getElementById('btn-share-undo') as HTMLButtonElement;
  const file = document.getElementById('share-file') as HTMLDetailsElement;
  let visit = 0; // each opening of the screen; an answer that comes after it was left is dropped
  let openNow = false;
  let news: MergeResult;

  const clock = (at: number) => new Date(at).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  const few = (names: string[]) => names.length > 3 ? `${names.length} courses` : names.join(', ');

  function show(kind: 'ready' | 'sent' | 'off', title: string, text: string) {
    card.dataset.state = kind;
    state.textContent = title;
    detail.textContent = text;
    steps.hidden = kind === 'off';
  }

  /** the list on the screen; returns what to share */
  function refresh(): SharedCourses {
    const shared = hooks.courses();
    const ready = shared.all.filter(course => course.gates); // without gates there is nothing to fly
    list.replaceChildren(...ready.map(course => {
      const row = document.createElement('li');
      const name = document.createElement('span');
      name.textContent = course.name;
      const gates = document.createElement('span');
      gates.textContent = course.gates === 1 ? '1 gate' : `${course.gates} gates`;
      row.append(name, gates);
      return row;
    }));
    undoButton.hidden = !hooks.canUndo();
    return shared;
  }

  async function open() {
    const mine = ++visit;
    openNow = true;
    news = { added: [], updated: [], deleted: [], currentTouched: false };
    const shared = refresh();
    address.textContent = '';
    if (!native?.openTrackShare) {
      file.open = true;
      return show('off', 'Desktop app only', 'Here you can save the course as a file and open that on the phone.');
    }
    show('off', 'Getting ready…', '');
    let info: TrackShareInfo;
    try {
      info = await native.openTrackShare(shared);
    } catch (error) {
      info = { port: 0, addresses: [], listening: false, error: error instanceof Error ? error.message : String(error) };
    }
    if (mine !== visit) return;
    if (!info.listening || !info.addresses.length) {
      file.open = true;
      return show('off', 'The phone can\'t connect', info.error ?? 'This PC is not on a network. Connect it to the same Wi-Fi as the phone.');
    }
    show('ready', 'Ready to sync', 'Waiting for your phone');
    address.textContent = info.addresses.join(' or ');
  }

  async function close() {
    visit++;
    openNow = false;
    await native?.closeTrackShare?.();
  }

  function newsText() {
    return [news.added.length && `New from the phone: ${few(news.added)}`, news.updated.length && `Updated: ${few(news.updated)}`,
      news.deleted.length && `Deleted on the phone: ${few(news.deleted)}`].filter(Boolean).join('. ');
  }

  native?.onTrackServed?.(served => {
    if (openNow) show('sent', 'Synced with your phone', `${newsText() || served.name} at ${clock(served.at)}`);
  });

  native?.onPhoneChanges?.(text => {
    if (!openNow) return; // left in the meantime: the phone sends it again next time
    const result = hooks.merge(readPhoneChanges(text));
    if (!result.added.length && !result.updated.length && !result.deleted.length) return;
    for (const kind of ['added', 'updated', 'deleted'] as const) news[kind] = [...new Set([...news[kind], ...result[kind]])];
    void native.updateTrackShare?.(refresh());
    show('sent', 'Synced with your phone', `${newsText()} at ${clock(Date.now())}`);
  });

  undoButton.addEventListener('click', () => {
    const names = hooks.undo();
    news = { added: [], updated: [], deleted: [], currentTouched: false };
    void native?.updateTrackShare?.(refresh());
    detail.textContent = `Back as before: ${few(names)}`;
  });

  return {
    open,
    close,
    /** a file name for Save file: "My track" -> "my-track.txt" */
    fileName: (name: string) => `${name.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '') || 'track'}.txt`,
  };
}
