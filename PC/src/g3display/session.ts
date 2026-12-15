// Display session: captures the Three.js canvas as JPEG and streams it
// to g3display on the goggles. Receives head tracking poses.

import {
  RecordReader, type BridgeMessage, type InfoMsg,
  OP_RECENTER, OP_QUIT, OP_HEADTRACK,
  encodeFrame, encodeControl,
} from './wire.ts';

export type HeadPose = { yaw: number; pitch: number; roll: number };

export class DisplaySession {
  private reader = new RecordReader();
  private send: (data: Uint8Array) => void;
  private info: InfoMsg | null = null;
  private streaming = false;
  private captureGen = 0;
  private lastCapture = 0;
  private captureInterval = 1000 / 30;
  private tracking = false;
  private quality = 0.82;

  onPose?: (pose: HeadPose) => void;
  onInfo?: (info: InfoMsg) => void;
  onLog?: (line: string) => void;
  onStatus?: (msg: string) => void;

  constructor(send: (data: Uint8Array) => void) {
    this.send = send;
  }

  feed(chunk: Uint8Array) {
    let messages: BridgeMessage[];
    try { messages = this.reader.feed(chunk); }
    catch (e) {
      this.reader = new RecordReader();
      this.onStatus?.(`Protocol error: ${e instanceof Error ? e.message : e}`);
      return;
    }
    for (const msg of messages) this.handle(msg);
  }

  private handle(msg: BridgeMessage) {
    switch (msg.type) {
      case 'info':
        this.info = msg;
        this.onInfo?.(msg);
        this.onStatus?.(`g3display v${msg.version}, ${msg.width}×${msg.height}`);
        break;
      case 'pose':
        if (!msg.active || !this.tracking) break;
        this.onPose?.({ yaw: msg.yaw, pitch: msg.pitch, roll: msg.roll });
        break;
    }
  }

  get isConfigured() { return this.info !== null; }
  get frameSize() { return this.info ? { width: this.info.width, height: this.info.height } : null; }
  get isStreaming() { return this.streaming; }

  startStreaming(fps = 30) {
    if (!this.info || this.streaming) return;
    this.captureGen++;
    this.captureInterval = 1000 / fps;
    this.lastCapture = 0;
    this.streaming = true;
    this.onStatus?.('Streaming');
  }

  captureFrame(canvas: HTMLCanvasElement) {
    if (!this.streaming || !this.info) return;
    const now = performance.now();
    if (now - this.lastCapture < this.captureInterval) return;
    this.lastCapture = now;
    const gen = this.captureGen;
    canvas.toBlob(blob => {
      if (!blob || gen !== this.captureGen) return;
      blob.arrayBuffer().then(buf => {
        if (gen !== this.captureGen) return;
        this.send(encodeFrame(new Uint8Array(buf)));
      });
    }, 'image/jpeg', this.quality);
  }

  stopStreaming() {
    this.captureGen++;
    this.streaming = false;
  }

  setHeadTracking(enabled: boolean) {
    this.tracking = enabled;
    this.send(encodeControl(OP_HEADTRACK, enabled));
  }

  recenter() {
    this.send(encodeControl(OP_RECENTER, true));
  }

  dispose() {
    this.stopStreaming();
    if (this.tracking) this.send(encodeControl(OP_HEADTRACK, false));
    try { this.send(encodeControl(OP_QUIT, true)); } catch { /* transport gone */ }
  }
}
