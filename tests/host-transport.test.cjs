'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const { setImmediate: tick } = require('node:timers/promises');
const settings = { protocol: 'rest', sampleRate: 48000, legacyRate: 48000 };
const token = 'b'.repeat(64);
const origin = 'http://127.0.0.1:21416/';
const generation = 3;
const modules = Promise.all([import('../src/api/BackendClient.js'), import('../src/audio/AudioTransport.js'),
  import('../src/api/LegacyVccAdapter.js')]);

async function fixture(t, { binary = true, busy = false, address = 'http://localhost:18888/' } = {}) {
  const [{ BackendClient }, { AudioTransport }, { LegacyVccAdapter }] = await modules;
  const status = { service_id: 'voice-changer-host', api_version: 1, instance_id: 'fixture', capabilities: ['events'],
    worker: { state: 'ready', generation }, audio_session: { version: 1, binary_pcm: binary, busy } };
  const info = structuredClone(require('./fixtures/legacy-vcc-info.json'));
  info.clientCapabilities.audioEpoch = true;
  const requests = [], sockets = [], frames = [], outputs = [], errors = [];
  let revision = 0, now = 0;
  class Socket {
    constructor(url) {
      this.url = url;
      sockets.push(this);
      queueMicrotask(() => this.onopen?.());
    }
    send(message) {
      if (typeof message === 'string') {
        this.hello = JSON.parse(message);
        this.reply(JSON.stringify({ ready: true }));
        return;
      }
      frames.push(message.slice(0));
      const response = message.slice(0);
      const view = new DataView(response);
      view.setFloat32(48, 10, true);
      view.setFloat32(52, 2, true);
      view.setFloat32(56, 1, true);
      now += 20;
      if (this.intercept) this.intercept(response);
      else this.reply(response);
    }
    reply(data) { queueMicrotask(() => this.onmessage({ data })); }
    close() { this.closed = true; }
  }
  const original = global.WebSocket;
  global.WebSocket = Socket;
  t.after(() => { global.WebSocket = original; });
  const client = new BackendClient({ native: true, origin, configure: async () => {},
    fetcher: async (url, init) => {
      const route = new URL(url).pathname;
      requests.push({ route, init, url });
      if (route === '/info') return Response.json(info);
      if (route === '/api/v1/status') return Response.json(status);
      if (route === '/api/v1/session/acquire') return busy
        ? Response.json({ error: { code: 'session_busy' } }, { status: 409 }) : Response.json({ token });
      if (route === '/api/v1/session/reset_audio') {
        revision++;
        return Response.json({ stream_epoch: String(revision).padStart(32, '0'), config_revision: revision });
      }
      if (route === '/api/v1/session/update_settings') {
        info.passThrough = init.body.get('val') === 'true';
        return Response.json(info);
      }
      if (route === '/api/v1/session/test') {
        const data = JSON.parse(init.body);
        return Response.json({ ...data, changedVoiceBase64: data.buffer });
      }
      if (route === '/api/v1/session/release') return Response.json({ released: true });
      throw Error('Unexpected route ' + route);
    } });
  assert.equal(await client.connect(address), true);
  const transport = new AudioTransport({ client, clock: () => now, onOutput: data => outputs.push(data),
    processorMetrics: () => ({ queuedFrames: 480 }), onError: error => errors.push(error) });
  t.after(() => transport.dispose());
  return { transport, client, requests, sockets, frames, outputs, errors, status, adapter: new LegacyVccAdapter(client) };
}

test('local Host warmup and live PCM share a lease but have independent streams and weighted metrics', async t => {
  const { transport, client, requests, sockets, frames, outputs } = await fixture(t);
  assert.equal(await transport.start({ ...settings, warmup: true }), true);
  assert.equal(outputs.length, 0);
  assert.equal(sockets[0].closed, true);
  assert.equal(sockets[1].url, 'ws://127.0.0.1:21416/api/v1/audio');
  assert.equal(sockets[1].hello.token, token);
  assert.equal(sockets[1].hello.config_revision, 2);
  const pcm = new Float32Array(4800);
  pcm.set([-1, -0.5, 0, 0.5, 1]);
  assert.equal(await transport.send(pcm), true);
  assert.equal(await transport.send(new Float32Array(9600)), true);
  const first = Buffer.from(frames[1]);
  assert.equal(first.toString('ascii', 0, 36), 'VCP1' + sockets[1].hello.stream_epoch);
  assert.equal(first.readUInt32LE(36), 2);
  assert.equal(first.readUInt32LE(40), 1);
  assert.equal(first.readUInt32LE(44), pcm.length);
  assert.deepEqual([48, 52, 56, 60].map(i => first.readFloatLE(i)), [-1, 10, -1, 0]);
  assert.deepEqual([64, 66, 68, 70, 72].map(i => first.readInt16LE(i)), [-32768, -16384, 0, 16384, 32767]);
  assert.equal(Buffer.from(frames[2]).readUInt32LE(40), 2);
  assert.equal(Buffer.from(frames[2]).readFloatLE(48), 20);
  assert.equal(outputs[0][0], -1);
  assert.equal(outputs[0][4], 1);
  const metrics = transport.getMetrics();
  assert.equal(metrics.linkRtf, 40 / 300);
  assert.equal(metrics.serverRtf, 20 / 300);
  assert.equal(metrics.hostQueueMs, 1);
  assert.equal(metrics.workerQueueMs, 2);
  await client.disconnect();
  assert.equal(sockets[1].closed, true);
  assert.equal(requests.at(-1).route, '/api/v1/session/release');
  for (const { url, route, init } of requests) {
    assert.ok(url.startsWith(origin) && !url.includes(token));
    if (!route.startsWith('/api/v1/session/')) continue;
    assert.equal(init.redirect, 'error');
    if (route.endsWith('/acquire')) {
      assert.equal(init.headers['X-VCC-Instance'], 'fixture');
      assert.equal(init.headers['X-VCC-Generation'], String(generation));
    } else assert.equal(init.headers['X-VCC-Session'], token);
    if (route.endsWith('/reset_audio')) assert.equal(init.headers['X-VCC-Transport'], 'pcm-v1');
  }
});

test('control handoff keeps the writer until the new configuration is acknowledged and reset', async t => {
  const { transport, client, adapter, requests, sockets } = await fixture(t);
  await transport.start(settings);
  assert.throws(() => client.host.acquire(), { code: 'session_busy' });
  assert.equal((await adapter.updateServerConfiguration({ pass_through: true })).pass_through, true);
  assert.equal(transport.state, 'stopped');
  assert.equal(sockets[0].closed, true);
  assert.deepEqual(requests.filter(r => r.init.method === 'POST').map(r => r.route.split('/').at(-1)),
    ['acquire', 'reset_audio', 'update_settings', 'reset_audio', 'release']);
});

test('busy lease never falls through to unowned reset or HTTP audio', async t => {
  const { transport, requests } = await fixture(t, { busy: true });
  await assert.rejects(transport.start(settings), { code: 'session_busy' });
  assert.equal(requests.at(-1).route, '/api/v1/session/acquire');
});

test('remote HTTPS does not negotiate local session or start a plaintext WebSocket', async t => {
  const { client, requests, sockets } = await fixture(t, { address: 'https://example.invalid:8443/' });
  assert.equal(client.host, null);
  assert.deepEqual(requests.map(r => r.route), ['/info']);
  assert.equal(sockets.length, 0);
});

test('older Host and non-48k audio use leased HTTP on both reset and test', async t => {
  for (const binary of [false, true]) {
    const { transport, requests, sockets, client, status } = await fixture(t, { binary });
    if (!binary) delete status.audio_session.binary_pcm;
    const rate = binary ? 44100 : 48000;
    await transport.start({ ...settings, sampleRate: rate, legacyRate: rate });
    assert.equal(await transport.send(new Float32Array(32)), true);
    assert.equal(transport.getMetrics().serverRtf, null);
    assert.equal(requests.at(-1).route, '/api/v1/session/test');
    assert.equal(requests.at(-1).init.headers['X-VCC-Session'], token);
    assert.equal(requests.at(-2).init.headers['X-VCC-Transport'], undefined);
    assert.equal(sockets.length, 0);
    await client.disconnect();
  }
});

test('wrong identity, revision, sequence or frame count stops immediately without replay', async t => {
  const { transport, sockets, outputs, requests, errors } = await fixture(t);
  for (const offset of [0, 4, 36, 40, 44]) {
    await transport.start(settings);
    const socket = sockets.at(-1);
    socket.intercept = data => { new Uint8Array(data)[offset] ^= 1; socket.reply(data); };
    assert.equal(await transport.send(new Float32Array(64)), false);
    assert.equal(transport.state, 'stopped');
    assert.equal(socket.closed, true);
  }
  assert.equal(errors.length, 5);
  assert.equal(outputs.length, 0);
  assert.ok(!requests.some(item => item.route.endsWith('/test')));
});

test('late response after stop is discarded and disconnect between frames silences the stream', async t => {
  const { transport, sockets, outputs, errors } = await fixture(t);
  await transport.start(settings);
  const first = sockets[0];
  let reply;
  first.intercept = data => { reply = data; };
  const old = transport.send(new Float32Array(16));
  transport.stop();
  assert.equal(await old, false);
  await transport.start(settings);
  first.reply(reply);
  await tick();
  assert.equal(outputs.length, 0);
  assert.equal(errors.length, 0);
  sockets[1].onclose();
  assert.equal(transport.state, 'stopped');
  assert.equal(errors[0].code, 'audio_disconnected');
});

test('a PCM timeout discards queued input without replaying it over HTTP or another socket', async t => {
  const { transport, sockets, outputs, requests, errors, frames } = await fixture(t);
  await transport.start(settings);
  sockets[0].intercept = () => {};
  const timer = global.setTimeout;
  t.mock.method(global, 'setTimeout', (fn, delay, ...args) => timer(fn, delay === 10000 ? 5 : delay, ...args));
  assert.deepEqual(await Promise.all([transport.send(new Float32Array(32)), transport.send(new Float32Array(32))]),
    [false, false]);
  assert.equal(errors[0].code, 'timeout');
  assert.equal(outputs.length, 0);
  assert.equal(frames.length, 1);
  assert.equal(sockets.length, 1);
  assert.equal(sockets[0].closed, true);
  assert.ok(!requests.some(item => item.route.endsWith('/test')));
});

test('a gap marks observation stale and refreshes without writing or extending the session', async t => {
  const { client, sockets, requests, status } = await fixture(t);
  const observed = [];
  const timer = global.setTimeout;
  let reconnect;
  t.mock.method(global, 'setTimeout', (fn, delay, ...args) => {
    if (delay === 2000) { reconnect = fn; return; }
    return timer(fn, delay, ...args);
  });
  const dispose = client.host.observe(host => observed.push(host));
  t.after(dispose);
  await tick();
  const events = sockets[0];
  assert.equal(events.url, 'ws://127.0.0.1:21416/api/v1/events');
  events.reply(JSON.stringify({ sequence: 1, status }));
  events.reply(JSON.stringify({ sequence: 3, status }));
  await tick();
  assert.equal(observed.length, 3);
  assert.equal(observed.at(-1), null);
  assert.equal(events.closed, true);
  status.worker.generation++;
  await reconnect();
  assert.equal(observed.at(-1).worker.generation, generation + 1);
  assert.equal(sockets.length, 2);
  assert.equal(requests.at(-1).route, '/api/v1/status');
  assert.ok(requests.every(item => !item.init.method || item.init.method === 'GET'));
});
