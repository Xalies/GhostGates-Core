// Syncs the courses with the GhostGates phone app over Wi-Fi.
// The phone broadcasts "GHOSTGATES-TRACKS?" on UDP TRACK_PORT; we answer it directly with every course of the
// library: "GHOSTGATES-TRACKS 1\n", then per course "@@ <name>\n# changed: <ms>\n<course text>", then "# sync: 2",
// a line "# deleted: <ms> <name>" for each title deleted or renamed here and "# empty: <ms> <name>" for each
// course without gates (an older phone app reads all these as comments). The phone takes over what is newer here
// and sends back what is newer there: "GHOSTGATES-SYNC 1\n", "# deleted:" lines and courses in the same form, in as many
// messages as it needs. There is no answer to those: the phone asks again and sees that they arrived, or repeats.
// Who wins is decided in src/course-library.ts and the phone's CourseLibrary.java, in the same way.
// An older phone app asks "GHOSTGATES-TRACK?" and gets the editor's course: "GHOSTGATES-TRACK 1\n<name>\n<course text>".
// The course text is ghostgates-pc's export format (Save file).
// The port is open only between start() and stop(): while the Sync with phone screen is on (main.js).
import { createSocket } from 'node:dgram';
import { appendFileSync, existsSync, mkdirSync, renameSync, statSync } from 'node:fs';
import { networkInterfaces } from 'node:os';
import { dirname } from 'node:path';

export const TRACK_PORT = 47321;
const REQUEST = 'GHOSTGATES-TRACK?';
const REQUEST_ALL = 'GHOSTGATES-TRACKS?';
const CHANGES = 'GHOSTGATES-SYNC 1\n';
const MAX_REPLY = 60_000; // one datagram; 32 gates are about 2 KB

/** @param {{ onServed?: Function, onPhoneChanges?: (text: string) => void, logPath?: string }} [options] logPath: file that gets every log line */
export function createTrackShare({ onServed, onPhoneChanges, logPath } = {}) {
  let socket = null;
  let error = null;
  let track = { name: '', text: '' };
  let library = { count: 0, only: '', deleted: 0, text: '' };
  const cleanName = name => String(name ?? '').replace(/[\r\n]/g, ' ').slice(0, 60) || 'Track';

  if (logPath) {
    try {
      mkdirSync(dirname(logPath), { recursive: true });
      if (existsSync(logPath) && statSync(logPath).size > 1024 * 1024) renameSync(logPath, logPath.replace(/\.log$/, '.old.log'));
    } catch { /* logging must never break the share */ }
  }
  function log(...args) {
    console.log('[track-share]', ...args);
    if (!logPath) return;
    try { appendFileSync(logPath, `${new Date().toISOString()} ${args.join(' ')}\n`); } catch { /* as above */ }
  }

  const info = () => ({ port: TRACK_PORT, addresses: addresses(), listening: Boolean(socket), error });

  /** open the port; gives info() once it is open, or could not be */
  async function start() {
    stop();
    const own = socket = createSocket({ type: 'udp4', reuseAddr: true });
    error = null;
    const settled = new Promise(resolve => {
      for (const event of ['listening', 'error', 'close']) own.once(event, resolve);
    });
    socket.on('error', err => {
      log('error:', err.message);
      if (socket !== own) return; // closed since
      error = err.code === 'EADDRINUSE' ? `UDP port ${TRACK_PORT} is in use by another program.` : err.message;
      stop();
    });
    socket.on('message', (message, remote) => {
      const text = message.toString('utf8');
      if (text.startsWith(CHANGES)) {
        if (socket !== own) return; // closed since
        const changes = text.slice(CHANGES.length);
        const titles = [...changes.matchAll(/^(?:@@ |# deleted: \d+ )(.+)$/gm)].map(m => `${m[0].startsWith('@@') ? '' : 'deleted '}"${m[1]}"`);
        log(`changes from ${remote.address}: ${titles.join(', ')}`);
        onPhoneChanges?.(changes);
        return;
      }
      const ask = text.trim();
      let reply, what;
      if (ask === REQUEST_ALL) {
        reply = Buffer.from(library.text, 'utf8');
        what = library.count === 1 ? `1 course ("${library.only}")` : `${library.count} courses`;
      } else if (ask === REQUEST) {
        if (!track.text) { log('request from', remote.address, 'but there is no track yet'); return; }
        reply = Buffer.from(`GHOSTGATES-TRACK 1\n${track.name}\n${track.text}`, 'utf8');
        what = `"${track.name}"`;
      } else {
        return;
      }
      if (reply.length > MAX_REPLY) { log(`too large to send: ${what}, ${reply.length} bytes`); return; }
      if (socket !== own) return; // closed since
      own.send(reply, remote.port, remote.address, err => {
        if (err) { log('reply to', remote.address, 'failed:', err.message); return; }
        log(`sent ${what}${ask === REQUEST_ALL && library.deleted ? ` and ${library.deleted} deleted` : ''} (${reply.length} B) to ${remote.address}:${remote.port}`);
        onServed?.({ address: remote.address, name: what, at: Date.now() });
      });
    });
    socket.on('listening', () => {
      own.setBroadcast(true);
      log('listening on UDP', TRACK_PORT, 'addresses', addresses().join(', ') || 'none');
    });
    socket.bind(TRACK_PORT);
    await settled;
    return info();
  }

  function stop() {
    if (!socket) return;
    const old = socket;
    socket = null;
    old.close();
    log('closed UDP', TRACK_PORT);
  }

  function addresses() {
    const found = Object.entries(networkInterfaces()).flatMap(([name, nets]) => (nets ?? [])
      .filter(net => net.family === 'IPv4' && !net.internal && !net.address.startsWith('169.254.'))
      .map(net => ({ address: net.address, virtual: /^(vEthernet|VirtualBox|VMware|WSL)/i.test(name) })));
    // a phone cannot reach the networks of virtual machines on this PC
    const real = found.filter(net => !net.virtual);
    return (real.length ? real : found).map(net => net.address);
  }

  return {
    start,
    stop,
    /** @param {{ current: object, all: object[], deleted: object[] }} shared see src/phone-share.ts */
    setCourses({ current, all, deleted }) {
      track = { name: cleanName(current.name), text: current.gates ? String(current.text) : '' };
      const ready = all.filter(c => c.gates), time = at => Math.max(0, Math.floor(Number(at) || 0));
      library = {
        count: ready.length,
        only: cleanName(ready[0]?.name),
        deleted: deleted.length,
        text: 'GHOSTGATES-TRACKS 1\n'
          + ready.map(c => `@@ ${cleanName(c.name)}\n# changed: ${time(c.changed)}\n${String(c.text).replace(/\r/g, '')}`).join('')
          + '# sync: 2\n'
          + deleted.map(d => `# deleted: ${time(d.at)} ${cleanName(d.name)}\n`).join('')
          + all.filter(c => !c.gates).map(c => `# empty: ${time(c.changed)} ${cleanName(c.name)}\n`).join(''),
      };
    },
  };
}
