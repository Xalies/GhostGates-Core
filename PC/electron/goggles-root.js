// Runtime root for DJI Goggles 3 over USB, ported from the phone app (Goggles.java / Duml.java).
// In stock USB mode the goggles expose a DUML pipe (bulk OUT 0x04 / IN 0x85). DJI Assistant's read-only
// handshake followed by DUML 07/64 [01] switches USB to acm,adb with a root adbd. Nothing is written to
// flash: a goggles restart returns them to stock.

const T8 = new Uint8Array(256);
const T16 = new Uint16Array(256);
for (let i = 0; i < 256; i++) {
  let c = i;
  for (let k = 0; k < 8; k++) c = c & 1 ? (c >>> 1) ^ 0x8c : c >>> 1;
  T8[i] = c;
  let d = i;
  for (let k = 0; k < 8; k++) d = d & 1 ? (d >>> 1) ^ 0x8408 : d >>> 1;
  T16[i] = d;
}

function crc8(bytes, length) {
  let c = 0x77;
  for (let i = 0; i < length; i++) c = T8[(c ^ bytes[i]) & 0xff];
  return c;
}

function crc16(bytes, length) {
  let c = 0x3692;
  for (let i = 0; i < length; i++) c = ((c >>> 8) & 0xff) ^ T16[(c ^ bytes[i]) & 0xff];
  return c;
}

export function dumlCommand(src, dst, seq, ack, cmdSet, cmdId, ...payload) {
  const total = 4 + 7 + payload.length + 2;
  const p = new Uint8Array(total);
  p[0] = 0x55;
  p[1] = total & 0xff;
  p[2] = (1 << 2) | ((total >> 8) & 0x03);
  p[3] = crc8(p, 3);
  p.set([src, dst, seq & 0xff, (seq >> 8) & 0xff, ack, cmdSet, cmdId, ...payload], 4);
  const c = crc16(p, total - 2);
  p[total - 2] = c & 0xff;
  p[total - 1] = c >> 8;
  return p;
}

export function assistantHandshake() {
  const frames = [
    dumlCommand(0x2a, 0x1f, 0x2710, 0x40, 0x00, 0x01),
    dumlCommand(0x2a, 0x5c, 0x2711, 0x40, 0x00, 0x51, 0x04),
    dumlCommand(0x2a, 0x9c, 0x2712, 0x42, 0x00, 0x32, 0x00),
    dumlCommand(0x2a, 0x9c, 0x2713, 0x42, 0x00, 0x32, 0x31, 0x31, 0x00, 0x00, 0x00),
  ];
  for (let i = 0; i < 24; i++) {
    frames.push(dumlCommand(0x2a, 0xbc, 0x2714 + i, 0x40, 0x00, 0x4f, 0x01, 0x00, i, 0x00, 0x00, 0xe8, 0x03, 0x00, 0x00));
  }
  return frames;
}

export const ROOT_COMMAND = () => dumlCommand(0x2a, 0x1b, 0x2711, 0x40, 0x07, 0x64, 0x01);

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

/** Sends the root command over the DUML pipe. Resolves once it is written; the goggles then re-enumerate. */
export async function sendRoot(log) {
  const { default: { usb } } = await import('usb');
  const device = await usb.findDeviceByIds(0x2ca3, 0x0020);
  if (!device) throw new Error('DJI Goggles 3 are not connected over USB.');
  const iface = device.configurations.flatMap(config => config.interfaces).find(entry => {
    const eps = entry.alternates[0].endpoints;
    return eps.some(e => e.direction === 'out' && e.endpointNumber === 4) && eps.some(e => e.direction === 'in' && e.endpointNumber === 5);
  });
  if (!iface) throw new Error('No DUML interface (0x04/0x85) on this USB configuration.');
  await device.open();
  let reading = true;
  let received = [];
  try {
    await device.claimInterface(iface.interfaceNumber);
    log(`claimed DUML interface ${iface.interfaceNumber}`);
    const pump = (async () => {
      while (reading) {
        try {
          const result = await device.transferIn(5, 65536);
          if (result.data?.byteLength) received.push(Buffer.from(result.data.buffer, result.data.byteOffset, result.data.byteLength));
        } catch {
          if (reading) await sleep(20);
        }
      }
    })();
    await sleep(400);
    log(`drained ${received.reduce((n, b) => n + b.length, 0)} bytes of DUML traffic`);
    received = [];
    const text = () => Buffer.concat(received).toString('latin1').replace(/[^\x20-\x7e]/g, ' ');
    for (const frame of assistantHandshake()) {
      await device.transferOut(4, frame);
      await sleep(80);
      if (text().includes('</dji>')) break;
    }
    const reply = text();
    const bytes = received.reduce((n, b) => n + b.length, 0);
    if (!reply.includes('</dji>')) throw new Error(`The goggles did not answer DJI's handshake (${bytes} bytes). They may still be starting up.`);
    const firmware = /formal="([^"]+)"/.exec(reply)?.[1];
    log(`handshake answered (${bytes} bytes)${firmware ? `, firmware ${firmware}` : ''}`);
    await device.transferOut(4, ROOT_COMMAND());
    log('root command 07/64 sent; the goggles reconnect with root ADB');
    reading = false;
    await Promise.race([pump, sleep(200)]);
  } finally {
    reading = false;
    await device.releaseInterface(iface.interfaceNumber).catch(() => {});
    await device.close().catch(() => {});
  }
}

/** kernel release -> [selinux_state phys, expected avc VA, expected ss VA]; same table as the phone app. */
const KNOWN_KERNELS = new Map([
  ['5.4.123-rt59-g9f5c230d0af7-ab29020', ['17b6648', 'ffffffc0117ad628', 'ffffffc0117bb2d0']], // fw 1300
  ['5.4.123-rt59-g4d0cc6697013-ab38460', ['17b6648', 'ffffffc0117ad628', 'ffffffc0117bb2d0']], // fw 1600
]);

/** SELinux permissive with the phone app's checks: known kernel, live enforcing word and both pointers, else no write. */
export async function selinuxPermissive(shell, log) {
  if ((await shell('cat /sys/fs/selinux/enforce 2>/dev/null; true')).trim() === '0') { log('SELinux already permissive'); return true; }
  const kernel = (await shell('uname -r')).trim();
  const known = KNOWN_KERNELS.get(kernel);
  if (!known) { log(`kernel ${kernel} is not in the verified table: SELinux left enforcing`); return false; }
  const base = parseInt(known[0], 16);
  const read32 = async address => {
    const value = (await shell(`/sbin/busybox devmem 0x${address.toString(16)} 32`)).trim();
    if (!/^0x[0-9a-f]{8}$/i.test(value)) throw new Error(`devmem read failed: ${value}`);
    return value.slice(2).toLowerCase();
  };
  const word = await read32(base);
  const avc = (await read32(base + 20)) + (await read32(base + 16));
  const ss = (await read32(base + 28)) + (await read32(base + 24));
  if (avc !== known[1] || ss !== known[2]) { log('selinux_state pointers mismatch: SELinux left enforcing'); return false; }
  if (word !== '01000100') { log(`unexpected enforcing word 0x${word}: SELinux left enforcing`); return false; }
  await shell(`/sbin/busybox devmem 0x${(base + 1).toString(16)} 8 0x00`);
  // the change can show a moment later (see Goggles.java), so look a few times before calling it failed
  let ok = false;
  for (let i = 0; i < 6 && !ok; i++) {
    if (i) await sleep(200);
    ok = (await shell('cat /sys/fs/selinux/enforce 2>/dev/null; true')).trim() === '0';
  }
  log(ok ? 'SELinux permissive' : 'SELinux write did not take');
  return ok;
}
