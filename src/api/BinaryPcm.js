import { BackendError } from './BackendClient.js';
import { MAX_LEGACY_SAMPLES, readInt16, writeInt16, validateOutput } from './LegacyPcmCodec.js';

const HEADER = 64;
const validCounter = value => Number.isInteger(value) && value > 0 && value <= 0xffffffff;
const invalid = () => new BackendError('invalid_audio_response', 'PCM 応答の形式が不正です。');
const disconnected = () => new BackendError('audio_disconnected', '音声用 WebSocket が切断されました。');

export class BinaryPcm {
  constructor(host, reset, onLost) {
    if (typeof reset.stream_epoch !== 'string' || !/^[0-9a-f]{32}$/i.test(reset.stream_epoch)
        || !validCounter(reset.config_revision)) throw invalid();
    this.identity = new TextEncoder().encode('VCP1' + reset.stream_epoch);
    this.revision = reset.config_revision;
    this.sequence = 0;
    this.socket = host.socket('audio');
    this.socket.binaryType = 'arraybuffer';
    this.socket.onmessage = ({ data }) => {
      if (this.pending) this.pending.resolve(data);
      else if (!this.closed) { this.close(); onLost(invalid()); }
    };
    this.socket.onerror = this.socket.onclose = () => {
      if (this.closed) return;
      const idle = !this.pending;
      this.close();
      if (idle) onLost(disconnected());
    };
  }
  close() {
    if (this.closed) return;
    this.closed = true;
    this.pending?.reject(disconnected());
    this.socket.close();
  }
  exchange(message, signal, timeoutMs, opening = false) {
    if (this.pending || this.closed) throw disconnected();
    signal.throwIfAborted();
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new BackendError('timeout', '音声用 WebSocket が応答しません。')), timeoutMs);
      const cancel = () => reject(signal.reason);
      signal.addEventListener('abort', cancel, { once: true });
      this.pending = { resolve, reject, cleanup: () => {
        clearTimeout(timer);
        signal.removeEventListener('abort', cancel);
      } };
      const send = () => {
        if (this.closed || signal.aborted) return;
        try { this.socket.send(message); } catch { reject(disconnected()); }
      };
      if (opening) this.socket.onopen = send;
      else send();
    }).finally(() => {
      this.socket.onopen = null;
      this.pending.cleanup();
      this.pending = null;
    });
  }
  async open(handshake, signal) {
    const data = await this.exchange(handshake, signal, 10000, true);
    let reply;
    try { reply = JSON.parse(data); } catch { throw invalid(); }
    if (reply?.ready !== true) throw invalid();
  }
  async convert(samples, { signal, timeoutMs = 10000, expectedSamples }, metrics = {}) {
    if (!validCounter(++this.sequence) || samples.length > MAX_LEGACY_SAMPLES) throw invalid();
    const frame = new ArrayBuffer(HEADER + samples.length * 2);
    const view = new DataView(frame);
    new Uint8Array(frame).set(this.identity);
    view.setUint32(36, this.revision, true);
    view.setUint32(40, this.sequence, true);
    view.setUint32(44, samples.length, true);
    [metrics.lastRoundTripMs, metrics.playbackQueueMs, metrics.monitorQueueMs, metrics.inputDropped]
      .forEach((value, i) => view.setFloat32(48 + i * 4, Number.isFinite(value) && value >= 0 ? value : -1, true));
    writeInt16(samples, new DataView(frame, HEADER));
    const data = await this.exchange(frame, signal, timeoutMs);
    if (!(data instanceof ArrayBuffer) || data.byteLength < HEADER) throw invalid();
    const response = new DataView(data);
    if (!new Uint8Array(frame, 0, 44).every((byte, index) => byte === response.getUint8(index))) {
      throw new BackendError('stale_session', '古い音声セッションの応答を破棄しました。');
    }
    const frames = response.getUint32(44, true);
    if (!frames || frames > MAX_LEGACY_SAMPLES || data.byteLength !== HEADER + 2 * frames) throw invalid();
    const timing = offset => {
      const value = response.getFloat32(offset, true);
      return Number.isFinite(value) && value >= 0 ? value : null;
    };
    return { output: validateOutput(readInt16(new DataView(data, HEADER)), expectedSamples),
      serverProcessingMs: timing(48), workerQueueMs: timing(52), hostQueueMs: timing(56) };
  }
}
