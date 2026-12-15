// GhostGates on goggles plugged into the PC, so a flying day needs no phone: its programs and the courses go there, and AR
// starts. The same steps and checks as the phone app (Goggles.java, ArState.java); goggles-root.js roots them before.
// `adb` runs one adb command against the goggles and gives its output; `log` writes a line to goggles.log.
import { createHash } from 'node:crypto';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { selinuxPermissive } from './goggles-root.js';

export const GOGGLES_DIR = '/data/local/tmp/ghostgates';
const WALLPAPER = 'ghostgates-avata-2.jpg';
/** what AR needs there; courses, records and recordings on the goggles are kept */
const FILES = ['ghostgates', 'ghostgates.sh', 'ghostgateshook.so', 'g3cap', 'g3vidhook.so', 'g3vid.sh', WALLPAPER];
const WIFI = '/data/local/tmp/goggles-wifi';
const UPDATE_FILES = ['core.version', 'wifi-panel', 'wifi-row.so', 'session.sh', 'core-updater', 'companion.sh'];
/** the courses this app sent before: of what is on the goggles, only those may be removed (the phone app has its own) */
const SENT = '.sent-by-com.xalies.ghostgates.pc';
/** the goggles' menu lists this many (CORE_MAXCOURSES) */
const MENU_COURSES = 32;
/** a course file name the goggles' shell can take as it is */
const PLAIN_NAME = /^[A-Za-z0-9][A-Za-z0-9._-]{0,80}\.txt$/;
const PUSH_MS = 60_000;

const md5 = data => createHash('md5').update(data).digest('hex');
const lines = text => text.split(/\r?\n/).map(line => line.trim()).filter(Boolean);
const checksums = text => new Map(lines(text).map(line => line.split(/\s+/)).map(([sum, name]) => [name, sum]));

// ---- courses

/** Which file each course goes to, and which files go: a course keeps the file with its title (also one the phone app
 *  sent), a new one is named after its title as the phone app does it.
 *  @param {{ name: string }[]} courses  @param {{ file: string, name: string }[]} there  @param {string[]} sentBefore */
export function planCourses(courses, there, sentBefore) {
  const plain = there.filter(entry => PLAIN_NAME.test(entry.file));
  const byTitle = new Map(plain.map(entry => [entry.name.toLowerCase(), entry.file]));
  const used = new Set(there.map(entry => entry.file.toLowerCase()));
  const files = courses.map(({ name }) => {
    const same = byTitle.get(name.toLowerCase());
    if (same) return same;
    const slug = name.toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-|-$/g, '').slice(0, 40) || 'course';
    let file = `${slug}.txt`;
    for (let i = 2; used.has(file); i++) file = `${slug}-${i}.txt`;
    used.add(file);
    byTitle.set(name.toLowerCase(), file);
    return file;
  });
  const gone = [...new Set(sentBefore)].filter(file => plain.some(entry => entry.file === file) && !files.includes(file));
  return { files, gone };
}

/** the course's file, with its title first: the goggles look for it in the first lines */
export function courseFile({ name, text }) {
  return `# name: ${name}\n${text.replace(/\r/g, '').replace(/^# name: .*\n?/m, '')}`;
}

function checkCourses(courses) {
  if (!Array.isArray(courses) || courses.length > 500) throw new Error('These courses are not right.');
  return courses.map(course => {
    const name = String(course?.name ?? '').replace(/[\r\n]/g, ' ').trim().slice(0, 40).trim();
    const text = String(course?.text ?? '');
    if (!name || !text || text.length > 60_000) throw new Error('One of the courses is not right.');
    return { name, text };
  });
}

/** Put the courses in the goggles' courses/ folder. All of them arrive before any is put in place, and the sums are
 *  compared there, so what it reports is what the goggles have. */
export async function sendCourses(adb, wanted, log, dir = GOGGLES_DIR) {
  const courses = checkCourses(wanted);
  const shell = command => adb(['shell', command]);
  const before = await shell(`mkdir -p ${dir}/courses && cat ${dir}/courses/${SENT} 2>/dev/null; echo ==; `
    + `for f in ${dir}/courses/*.txt; do [ -f "$f" ] && echo "@ \${f##*/}" && grep -m1 '^# name: ' "$f"; done; true`);
  const [sent, list = ''] = before.split(/^==\r?$/m);
  const there = [];
  for (const line of lines(list)) {
    if (line.startsWith('@ ')) there.push({ file: line.slice(2), name: line.slice(2).replace(/\.txt$/i, '') });
    else if (line.startsWith('# name: ') && there.length) there.at(-1).name = line.slice(8).trim();
  }
  const { files, gone } = planCourses(courses, there, lines(sent));

  const local = mkdtempSync(join(tmpdir(), 'ghostgates-courses-'));
  const staging = `${dir}/courses.pc`;
  try {
    const sums = courses.map((course, i) => {
      const data = courseFile(course);
      writeFileSync(join(local, files[i]), data);
      return md5(data);
    });
    writeFileSync(join(local, SENT), files.map(file => `${file}\n`).join(''));
    await shell(`rm -rf ${staging} && mkdir -p ${staging}`);
    await adb(['push', `${local}/.`, `${staging}/`], PUSH_MS);
    const out = await shell(`cd ${dir}/courses && chmod 644 ${staging}/${SENT}`
      + (files.length ? ` ${staging}/*.txt && mv -f ${staging}/*.txt .` : '')
      + ` && mv -f ${staging}/${SENT} .${gone.length ? ` && rm -f ${gone.join(' ')}` : ''} && rm -rf ${staging}`
      + (files.length ? ` && md5sum ${files.join(' ')}` : '') + ' && echo == && ls | grep -c \'\\.txt$\'; true');
    const [have, total = ''] = out.split(/^==\r?$/m);
    const got = checksums(have);
    if (!total.trim() || files.some((file, i) => got.get(file) !== sums[i])) throw new Error('The goggles did not keep all the courses. Try again.');
    const count = Number(total);
    log(`courses: sent ${files.length} (${files.join(', ') || 'none'}), removed ${gone.length}${gone.length ? ` sent before (${gone.join(', ')})` : ''}; ${count} there now`);
    return { sent: files.length, removed: gone.length, total: count, tooMany: count > MENU_COURSES ? MENU_COURSES : 0 };
  } finally {
    rmSync(local, { recursive: true, force: true });
  }
}

// ---- GhostGates itself

/** Compare the numeric release fields as the Android companion does. Reject malformed markers before replacing files. */
function versionCode(version) {
  if (!/^(0|[1-9][0-9]{0,8})(\.(0|[1-9][0-9]?)){2}$/.test(version) || version === '0.0.0') {
    throw new Error('Invalid Core version. Check Software Updates.');
  }
  const [major, minor, patch] = version.split('.').map(Number);
  return major * 10000 + minor * 100 + patch;
}

/** Only Core release builds include the marker and updater. Ignore leftover build output in the full app. */
export function coreRelease(folder, appVersion) {
  if (!appVersion) return null;
  versionCode(appVersion);
  const marker = join(folder, 'core-updates', 'core.version');
  const signed = existsSync(marker);
  if (signed && readFileSync(marker, 'utf8') !== `${appVersion}\n`) {
    throw new Error('The bundled Core version does not match this app.');
  }
  return { version: appVersion, signed };
}

/** AR and the temporary menu share the display. Wait for both stock services after the panel listener exits. */
export async function prepareGogglesDisplay(adb, dir = GOGGLES_DIR) {
  const guard = `if [ -e ${dir}/core.installing ]; then echo RECOVER; exit; fi; `
    + `if [ -e ${WIFI}/paused ] || pidof core-updater >/dev/null; then echo OPEN; exit; fi; `;
  const output = await adb(['shell', guard
    + 'if pidof wifi-panel >/dev/null; then '
    + "if ! head -n 3 /proc/display/plane | grep -q 'actually disabled'; then echo ACTIVE; exit; fi; "
    + `sh ${WIFI}/session.sh stop || exit 1; `
    + `i=0; while [ -p ${WIFI}/events ] || pidof wifi-panel >/dev/null || [ "$(getprop init.svc.dji_glasses)" != running ] `
    + '|| [ "$(getprop init.svc.dji_arhome)" != running ]; do [ "$i" -lt 20 ] || exit; sleep 1; i=$((i+1)); done; fi; '
    + guard + 'echo READY'], 25_000);
  const result = lines(output).at(-1);
  if (result === 'RECOVER') throw new Error('A Core update was interrupted. Open Software Updates in GhostGates Core to recover.');
  if (result === 'OPEN') throw new Error('Close Wi-Fi or Software Updates in the goggles first.');
  if (result === 'ACTIVE') throw new Error('Disconnect the aircraft before closing the Wi-Fi session.');
  if (result !== 'READY') throw new Error('The goggles menu is still busy. Try again in a moment.');
}

/** Copy the programs that differ. Not while AR is up. A file is put in place whole: the goggles may still have the old one open. */
export async function deploy(adb, folder, log, dir = GOGGLES_DIR, release = null) {
  const missing = FILES.filter(name => !existsSync(join(folder, name)));
  if (missing.length) throw new Error(`This app came without GhostGates for the goggles (${missing.join(', ')}). From source: run Goggles\\build.ps1.`);
  await prepareGogglesDisplay(adb, dir);
  const there = await adb(['shell', `mkdir -p ${dir}/flights && cd ${dir} || exit 1; `
    + `if [ -f core.version ]; then echo "CORE $(cat core.version)"; fi; md5sum ${FILES.join(' ')} 2>/dev/null; true`]);
  const installed = lines(there).find(line => /^CORE( |$)/.test(line))?.slice(5);
  if (release && installed !== undefined && versionCode(installed) > versionCode(release.version)) {
    log(`Keeping Core ${installed} on the goggles (bundled ${release.version})`);
    return 0;
  }
  const have = checksums(there);
  const changed = FILES.filter(name => have.get(name) !== md5(readFileSync(join(folder, name))));
  for (const name of changed) await adb(['push', join(folder, name), `${dir}/${name}.pc`], PUSH_MS);
  if (changed.length) {
    const install = changed.map(name => `chmod ${name === WALLPAPER ? '644' : '755'} ${name}.pc && mv -f ${name}.pc ${name}`);
    await adb(['shell', `cd ${dir} && rm -f core.version && ${install.join(' && ')}`]);
    const now = await adb(['shell', `cd ${dir} && md5sum ${changed.join(' ')}`]);
    const checked = checksums(now);
    if (changed.some(name => checked.get(name) !== md5(readFileSync(join(folder, name))))) throw new Error('GhostGates did not arrive on the goggles whole. Try again.');
  }
  if (release?.signed && (changed.length || installed !== release.version)) {
    const marked = await adb(['shell', `cd ${dir} && echo ${release.version} > core.version.pc && chmod 644 core.version.pc `
      + '&& mv -f core.version.pc core.version && echo OK']);
    if (marked.trim() !== 'OK') throw new Error('Could not save the installed Core version. Try again.');
  }
  log(changed.length ? `GhostGates on the goggles updated: ${changed.join(', ')}` : 'GhostGates on the goggles is up to date');
  return changed.length;
}

/** Install the local baseline and temporary menu. Network use is requested only from inside the goggles. */
export async function softwareUpdates(adb, state, folder, release, log) {
  if (!release?.signed) throw new Error('Software Updates needs a signed Core release.');
  const local = join(folder, 'core-updates');
  if (UPDATE_FILES.some(name => !existsSync(join(local, name)))) throw new Error('The Core updater is incomplete. Reinstall this app.');
  if (!['idle', 'failed'].includes(await readArState(adb, state))) throw new Error('Choose QUIT AR in the goggles before opening Software Updates.');
  const incoming = `${WIFI}/incoming`;
  await adb(['shell', `umask 077; mkdir -p ${incoming} && chmod 700 ${WIFI} ${incoming}`]);
  for (const name of UPDATE_FILES) await adb(['push', join(local, name), `${incoming}/${name}`], PUSH_MS);
  const tools = checksums(await adb(['shell', `cd ${incoming} && md5sum ${UPDATE_FILES.join(' ')}`]));
  if (UPDATE_FILES.some(name => tools.get(name) !== md5(readFileSync(join(local, name))))) {
    throw new Error('The Core updater did not arrive on the goggles whole. Try again.');
  }
  const prepare = lines(await adb(['shell', `sh ${incoming}/companion.sh prepare`], 30_000)).at(-1);
  if (prepare === 'READY') await deploy(adb, folder, log, GOGGLES_DIR, release);
  else if (prepare !== 'RECOVER') throw new Error(prepare || 'Could not prepare Software Updates.');
  const start = lines(await adb(['shell', `sh ${WIFI}/companion.sh start`], 25_000)).at(-1);
  if (start !== 'OK') throw new Error(start || 'Could not start Software Updates.');
  log(`Software Updates ready (${prepare})`);
}

// ---- starting AR

// is ghostgates drawing; then ghostgates.sh's phase ("<phase> <pid>") and what that pid is now (see ArState.java)
const STATE = `pidof ghostgates >/dev/null && echo RUN || echo IDLE; p=$(cat ${GOGGLES_DIR}/phase 2>/dev/null); `
  + 'echo "${p:--} $([ -n "$p" ] && (tr \'\\0\' \' \' < /proc/${p##* }/cmdline) 2>/dev/null)"';
const START_MS = 60_000;

/** AR on the goggles as a whole. It remembers a start made here, to tell one that failed from AR that is just off. */
export function createArState() {
  let launchedAt = 0, phaseSeen = false, last = 'idle';
  return {
    launched(now = Date.now()) { launchedAt = now; phaseSeen = false; last = 'starting'; },
    /** @returns {'idle'|'starting'|'running'|'stopping'|'failed'} failed: once, when a start made here came to nothing */
    read(out, now = Date.now()) {
      const [drawing, line = '-'] = lines(out);
      const [word, pid, ...command] = line.split(/\s+/);
      // a file left by a script that was killed, or from before a restart, counts only just after a start
      const phase = pid && (command.length ? command.join(' ').includes('ghostgates.sh') : launchedAt) ? word : '-';
      if (phase !== '-') phaseSeen = true;
      const was = last;
      if (drawing === 'RUN') { launchedAt = 0; last = 'running'; }
      else if (phase === 'restore') last = 'stopping';
      else if (phase === 'draw') last = was === 'running' || was === 'stopping' ? 'stopping' : 'starting';
      else if (phase !== '-') last = 'starting';
      else if (launchedAt && !phaseSeen && now - launchedAt < START_MS) last = 'starting';
      else {
        last = 'idle';
        if (launchedAt) { launchedAt = 0; return 'failed'; }
      }
      return last;
    },
  };
}
export const readArState = async (adb, state) => state.read(await adb(['shell', STATE]));

/** Start AR, until QUIT AR in the goggles menu. Refuses while anything else draws there. */
export async function startAr(adb, state, log) {
  const shell = command => adb(['shell', command]);
  const now = await readArState(adb, state);
  if (now === 'running') throw new Error('AR is already running.');
  if (now === 'starting' || now === 'stopping') throw new Error('The goggles are still busy with AR. Wait a moment.');
  const drawing = lines(await shell('for p in g3view g3st3d g3ar g3display; do [ -n "$(pidof $p)" ] && echo $p; done; true'));
  if (drawing.includes('g3display')) throw new Error('The goggles show the PC\'s stream. Stop it in Test fly first.');
  if (drawing.length) throw new Error(`${drawing.join(' ')} is using the goggles' display.`);
  await prepareGogglesDisplay(adb);
  if (!await selinuxPermissive(shell, log)) throw new Error('This goggles firmware is not supported. See goggles.log.');
  // the sleep keeps this shell open until setsid has let go of it; without it the new program dies with the shell
  await shell(`cd ${GOGGLES_DIR}; setsid sh -c 'echo $$ > /acct/cgroup.procs; sh ghostgates.sh 0' </dev/null >/dev/null 2>&1 & sleep 2`);
  state.launched();
  log('AR starting: 10 beeps in the goggles, then it draws until QUIT AR in their menu');
}

/** why a start came to nothing: the goggles' own log goes into ours */
export async function whyFailed(adb, log) {
  const tail = lines(await adb(['shell', `tail -n 25 ${GOGGLES_DIR}/ghostgates.log 2>/dev/null; true`]).catch(() => ''));
  for (const line of tail) log(`  goggles: ${line}`);
  const said = tail.findLast(line => line.startsWith('refusing: '));
  return said ? `The goggles said: ${said.slice(10)}.` : '';
}
