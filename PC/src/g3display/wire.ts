// g3display wire protocol — simple binary framing for the goggles display receiver.
// All messages: u32 BE payload length + u8 type + payload.

export const G3D_PORT = 43210;
export const MAX_MSG = 2 << 20;

// PC → goggles
export const MSG_FRAME = 0x01;
export const MSG_CONTROL = 0x02;

// goggles → PC
export const MSG_INFO = 0x81;
export const MSG_POSE = 0x82;

export const OP_RECENTER = 1;
export const OP_QUIT = 2;
export const OP_HEADTRACK = 3;

export interface InfoMsg { type: 'info'; width: number; height: number; version: number }
export interface PoseMsg { type: 'pose'; yaw: number; pitch: number; roll: number; active: boolean }
export type BridgeMessage = InfoMsg | PoseMsg;

export function encodeFrame(jpeg: Uint8Array): Uint8Array {
  const total = 1 + jpeg.length;
  const out = new Uint8Array(4 + total);
  const v = new DataView(out.buffer);
  v.setUint32(0, total);
  out[4] = MSG_FRAME;
  out.set(jpeg, 5);
  return out;
}

export function encodeControl(operation: number, enabled: boolean): Uint8Array {
  const out = new Uint8Array(4 + 1 + 2);
  const v = new DataView(out.buffer);
  v.setUint32(0, 3); // 1 type + 2 payload
  out[4] = MSG_CONTROL;
  out[5] = operation;
  out[6] = enabled ? 1 : 0;
  return out;
}

function decodeInfo(payload: Uint8Array): InfoMsg {
  const v = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    type: 'info',
    width: v.getUint16(0, true),
    height: v.getUint16(2, true),
    version: payload[4],
  };
}

function decodePose(payload: Uint8Array): PoseMsg {
  const v = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    type: 'pose',
    yaw: v.getFloat32(0, true),
    pitch: v.getFloat32(4, true),
    roll: v.getFloat32(8, true),
    active: payload[12] !== 0,
  };
}

export class RecordReader {
  private buf: Uint8Array = new Uint8Array(0);
  private pos = 0;

  feed(chunk: Uint8Array): BridgeMessage[] {
    if (this.pos > 0) {
      const remaining = new Uint8Array(this.buf.length - this.pos + chunk.length);
      remaining.set(this.buf.subarray(this.pos));
      remaining.set(chunk, this.buf.length - this.pos);
      this.buf = remaining;
      this.pos = 0;
    } else if (this.buf.length === 0) {
      this.buf = new Uint8Array(chunk);
    } else {
      const combined = new Uint8Array(this.buf.length + chunk.length);
      combined.set(this.buf);
      combined.set(chunk, this.buf.length);
      this.buf = combined;
    }

    const messages: BridgeMessage[] = [];
    while (this.buf.length - this.pos >= 5) {
      const v = new DataView(this.buf.buffer, this.buf.byteOffset + this.pos);
      const len = v.getUint32(0);
      if (len < 1 || len > MAX_MSG) throw new Error(`invalid message length: ${len}`);
      if (this.buf.length - this.pos - 4 < len) break;
      const type = this.buf[this.pos + 4];
      const payload = this.buf.subarray(this.pos + 5, this.pos + 4 + len);
      this.pos += 4 + len;

      if (type === MSG_INFO && payload.length >= 5) {
        messages.push(decodeInfo(payload));
      } else if (type === MSG_POSE && payload.length >= 13) {
        messages.push(decodePose(payload));
      }
    }
    if (this.pos > 0 && this.pos > this.buf.length / 2) {
      this.buf = this.buf.slice(this.pos);
      this.pos = 0;
    }
    return messages;
  }
}
