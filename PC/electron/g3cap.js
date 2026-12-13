const MAGIC = Buffer.from('G3CJ');
const MAX_FRAME = 8 * 1024 * 1024;

export function createFrameReader() {
  let pending = Buffer.alloc(0);
  let frame = null;
  let sequence = 0;
  let diagnostic = '';

  function discard(start, end) {
    const skipped = pending.subarray(start, end).toString('latin1');
    if (/^[\t\r\n\x20-\x7e]*$/.test(skipped)) diagnostic = (diagnostic + skipped).slice(-500);
  }

  return {
    feed(chunk) {
      pending = Buffer.concat([pending, chunk]);
      let offset = 0;
      while (offset < pending.length) {
        const start = pending.indexOf(MAGIC, offset);
        if (start === -1) {
          const keepFrom = Math.max(offset, pending.length - MAGIC.length + 1);
          discard(offset, keepFrom);
          offset = keepFrom;
          break;
        }
        discard(offset, start);
        offset = start;
        if (pending.length - start < 8) break;
        const length = pending.readUInt32LE(start + 4);
        if (length < 4 || length > MAX_FRAME) {
          offset++;
          continue;
        }
        const end = start + 8 + length;
        if (end > pending.length) break;
        if (pending[start + 8] === 0xff && pending[start + 9] === 0xd8 &&
            pending[end - 2] === 0xff && pending[end - 1] === 0xd9) {
          frame = pending.subarray(start + 8, end);
          sequence++;
        }
        offset = end;
      }
      pending = pending.subarray(offset);
    },
    latest(after) {
      return frame && sequence > after ? { sequence, data: new Uint8Array(frame) } : null;
    },
    diagnostic() { return diagnostic.trim(); },
  };
}
