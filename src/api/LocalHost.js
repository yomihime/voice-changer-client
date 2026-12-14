// Only negotiate a session with the local Host. In Tauri every request still
// goes through the same-origin page server, including both WebSockets.
function local(url) {
  return ['localhost', '127.0.0.1', '[::1]'].includes(new URL(url).hostname);
}

function sessionError(code, message) {
  return Object.assign(new Error(message), { code });
}

function supported(status) {
  return status?.service_id === 'voice-changer-host' && status.api_version === 1
    && status.audio_session?.version === 1 && !status.lan
    && typeof status.instance_id === 'string' && status.instance_id.length > 0
    && Number.isSafeInteger(status.worker?.generation);
}

export async function discoverLocalHost(client, generation) {
  if (!local(client.state.address) || !local(client.endpoint('/api/v1/status'))) return null;
  const host = new LocalHost(client, generation);
  try {
    const status = await host.snapshot();
    if (!supported(status)) return null;
    host.extendedSession = typeof status.audio_session.binary_pcm === 'boolean';
    return host;
  } catch (error) {
    // A standalone VCC has /info and /test without a Host API.
    if (error.status === 404 || error.status === 405 || error.code === 'invalid_response') return null;
    throw error;
  }
}

class LocalHost {
  constructor(client, generation) {
    this.client = client;
    this.generation = generation;
    this.releasing = Promise.resolve();
  }
  snapshot() {
    return this.client.json('/api/v1/status', { generation: this.generation, redirect: 'error',
      signal: AbortSignal.timeout(this.client.timeoutMs) });
  }
  socket(path) {
    this.client.assertGeneration(this.generation);
    const url = new URL(this.client.endpoint('/api/v1/' + path));
    url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
    return new WebSocket(url.href);
  }
  async claim() {
    await this.releasing;
    // Re-read identity before each new lease, including after a Worker restart.
    const status = await this.snapshot();
    if (!supported(status) || status.worker.state !== 'ready') {
      throw sessionError('worker_unavailable', 'Host と推論サービスの接続を確認してください。');
    }
    const reply = await this.client.json('/api/v1/session/acquire', {
      generation: this.generation, redirect: 'error', method: 'POST', body: '{}',
      headers: { 'Content-Type': 'application/json', 'X-VCC-Instance': status.instance_id,
        'X-VCC-Generation': String(status.worker.generation) }, signal: AbortSignal.timeout(4500)
    }).catch(error => {
      if (error.status === 409) throw sessionError('session_busy', '別のセッションが使用中か、推論サービスが再起動しました。');
      throw error;
    });
    if (typeof reply?.token !== 'string' || !/^[a-f0-9]{64}$/.test(reply.token)) {
      throw sessionError('invalid_response', 'Host のセッション情報が不正です。');
    }
    const token = reply.token;
    return {
      binary: status.audio_session.binary_pcm === true && typeof WebSocket !== 'undefined',
      authorize: headers => ({ redirect: 'error', headers: { ...headers, 'X-VCC-Session': token } }),
      handshake: ({ stream_epoch, config_revision }) => JSON.stringify({ token, stream_epoch, config_revision })
    };
  }
  // The control adapter can retain the lease across a synchronous audio stop.
  // An independent second audio writer must never share the first writer's token.
  acquire(control = false) {
    this.client.assertGeneration(this.generation);
    if (this.owner && !control) throw sessionError('session_busy', '音声セッションを使用中です。');
    const owner = this.owner ??= { ready: this.claim(), users: 0 };
    owner.users++;
    return { ready: owner.ready, release: () => {
      if (--owner.users) return;
      this.owner = null;
      this.releasing = owner.ready.then(lease => this.client.json('/api/v1/session/release', {
        generation: this.generation, method: 'POST', body: '{}', signal: AbortSignal.timeout(2000),
        ...lease.authorize({ 'Content-Type': 'application/json' })
      })).catch(() => {}); // A lost connection is reclaimed by the Host's idle timeout.
      return this.releasing;
    } };
  }
  observe(listener) {
    let stopped = false, socket, timer;
    const retry = () => {
      if (stopped) return;
      clearTimeout(timer);
      const previous = socket;
      socket = null;
      previous?.close();
      listener(null);
      timer = setTimeout(connect, 2000);
    };
    const connect = async () => {
      try {
        const status = await this.snapshot();
        if (stopped) return;
        if (!supported(status)) return retry();
        listener(status);
        if (!this.extendedSession || !status.capabilities?.includes('events')) {
          timer = setTimeout(connect, 2000);
          return;
        }
        let sequence = 0;
        const current = socket = this.socket('events');
        timer = setTimeout(retry, 5000);
        current.onclose = current.onerror = () => { if (socket === current) retry(); };
        current.onmessage = event => {
          if (socket !== current) return;
          let data;
          try { data = JSON.parse(event.data); } catch { return retry(); }
          if (data?.sequence !== ++sequence || !supported(data.status)) return retry();
          clearTimeout(timer);
          timer = setTimeout(retry, 5000);
          listener(data.status);
        };
      } catch { retry(); }
    };
    void connect();
    const dispose = () => {
      stopped = true;
      clearTimeout(timer);
      socket?.close();
      socket = null;
      unsubscribe();
    };
    const unsubscribe = this.client.onInvalidate(dispose);
    return dispose;
  }
}
