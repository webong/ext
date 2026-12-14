import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createSelectedVideoOperations } from './video.mjs';

class Events {
  listeners = new Map();

  addEventListener(name, callback) {
    if (!this.listeners.has(name)) this.listeners.set(name, new Set());
    this.listeners.get(name).add(callback);
  }

  removeEventListener(name, callback) {
    this.listeners.get(name)?.delete(callback);
  }

  emit(name, isTrusted = true) {
    for (const callback of this.listeners.get(name) ?? []) {
      callback({ isTrusted, preventDefault() {}, stopPropagation() {} });
    }
  }

  listenerCount() {
    return Array.from(this.listeners.values()).reduce((count, callbacks) => count + callbacks.size, 0);
  }
}

class Video extends Events {
  constructor(document) {
    super();
    Object.assign(this, {
      ownerDocument: document, isConnected: true, ended: false, paused: false,
      currentTime: 1.5, duration: Infinity, videoWidth: 320, videoHeight: 180, readyState: 4,
      playbackRate: 1.25, requests: 0, plays: 0,
    });
  }

  requestVideoFrameCallback(callback) { this.frameCallback = callback; return 1; }
  cancelVideoFrameCallback() { this.frameCallback = null; }
  contains(node) { return node === this; }

  showFrame() {
    const callback = this.frameCallback;
    this.frameCallback = null;
    callback(30, { mediaTime: 1.5, presentedFrames: 18, captureTime: 200, hostileField: 'discard' });
  }

  requestFullscreen() {
    this.requests++;
    return new Promise(resolve => { this.completeRequest = resolve; });
  }

  pause() { this.paused = true; }

  async play() {
    this.plays++;
    this.paused = false;
  }
}

function fixture(t, { fullscreenEnabled = true, frameTiming = true } = {}) {
  t.mock.timers.enable({ apis: ['setTimeout', 'Date'], now: 50_000 });
  const document = new Events();
  const navigator = { userActivation: { isActive: true } };
  const video = new Video(document);
  const control = new Video(document);
  const buttons = new Set();
  const observers = new Set();
  const elements = new Map([['target', video], ['control', control]]);
  class MutationObserver {
    constructor(callback) { this.callback = callback; }
    observe() { observers.add(this); }
    disconnect() { observers.delete(this); }
  }
  Object.assign(document, {
    defaultView: { HTMLVideoElement: Video, MutationObserver }, fullscreenEnabled, fullscreenElement: null,
    body: { append: button => buttons.add(button) },
    getElementById: id => elements.get(id) ?? null,
    createElement() {
      const button = new Events();
      button.style = {};
      button.remove = () => buttons.delete(button);
      return button;
    },
    async exitFullscreen() {
      this.fullscreenElement = null;
      this.emit('fullscreenchange');
    },
  });
  if (!frameTiming) video.requestVideoFrameCallback = undefined;
  const api = createSelectedVideoOperations({ document, navigator });
  const call = (name, payload, context) => api.methods[name](payload, context);
  const bind = () => call('video.bind', { elementId: 'target' });
  const replace = () => {
    video.isConnected = false;
    const replacement = new Video(document);
    elements.set('target', replacement);
    for (const observer of observers) observer.callback([{ removedNodes: [video] }]);
    return replacement;
  };
  const reinsert = () => {
    for (const observer of observers) observer.callback([{ removedNodes: [video] }]);
  };
  t.after(() => api.close());
  return { api, bind, call, replace, reinsert, document, navigator, video, control, buttons, observers };
}

test('selected video bounds observations and keeps exact original element identity', t => {
  const { bind, call, replace, video, control, observers } = fixture(t);
  const selection = bind();
  assert.equal(selection.expiresAt, 170_000);
  assert.deepEqual(selection.observations, ['playback', 'frame-timing']);
  assert.throws(() => call('video.bind', { elementId: 'control' }), { code: 'busy' });
  video.showFrame();
  assert.deepEqual(call('video.observe', selection), {
    currentTime: 1.5, duration: null, width: 320, height: 180, paused: false, playbackRate: 1.25, readyState: 4,
    frame: { mediaTime: 1.5, presentedFrames: 18 },
  });
  assert.throws(() => call('video.observe', selection), { code: 'busy' });
  t.mock.timers.tick(250);
  assert.ok(call('video.observe', selection));
  const replacement = replace();
  assert.throws(() => call('video.observe', selection), { code: 'stale' });
  assert.equal(observers.size, 0);
  assert.equal(video.frameCallback, null);
  assert.equal(video.listenerCount(), 0);
  assert.equal(replacement.frameCallback, undefined);
  assert.equal(control.listenerCount(), 0);
  assert.notEqual(bind().video, selection.video);
});

test('fullscreen appears only with document support and optional frame delivery is negotiated', t => {
  const { api, bind, call } = fixture(t, { fullscreenEnabled: false, frameTiming: false });
  assert.deepEqual(api.capabilities, ['video.bind', 'video.observe', 'video.release']);
  const selection = bind();
  assert.equal(selection.fullscreen, false);
  assert.deepEqual(selection.observations, ['playback']);
  assert.equal('frame' in call('video.observe', selection), false);
});

test('video access ends on stall, end, temporary removal and lease expiry', t => {
  const { bind, call, video, reinsert } = fixture(t);
  let selection = bind();
  video.emit('waiting');
  t.mock.timers.tick(2999);
  video.emit('playing');
  t.mock.timers.tick(1);
  assert.ok(call('video.observe', selection));
  video.emit('waiting');
  t.mock.timers.tick(3000);
  assert.throws(() => call('video.observe', selection), { code: 'stale' });

  for (const event of ['stalled', 'ended']) {
    selection = bind();
    video.emit(event, false);
    assert.equal(video.listenerCount(), 7);
    video.emit(event);
    assert.throws(() => call('video.observe', selection), { code: 'stale' });
  }
  selection = bind();
  reinsert();
  assert.throws(() => call('video.observe', selection), { code: 'stale' });

  selection = bind();
  t.mock.timers.tick(120_000);
  assert.throws(() => call('video.observe', selection), { code: 'stale' });
  assert.equal(video.listenerCount(), 0);
});

test('trusted activation requests fullscreen synchronously and observed exit restores playback', async t => {
  const { bind, call, document, navigator, video, control, buttons } = fixture(t);
  const selection = bind();
  assert.equal(call('video.fullscreen.arm', selection).state, 'armed');
  const [button] = buttons;
  assert.equal(button.textContent, 'Enter video fullscreen');
  button.emit('click', false);
  navigator.userActivation.isActive = false;
  button.emit('click');
  assert.equal(video.requests, 0);
  navigator.userActivation.isActive = true;
  button.emit('click');
  assert.equal(video.requests, 1);
  assert.equal(buttons.size, 0);
  video.completeRequest();
  await Promise.resolve();
  assert.equal(call('video.fullscreen.status', selection).state, 'requesting');

  document.fullscreenElement = video;
  document.emit('fullscreenchange', false);
  assert.equal(call('video.fullscreen.status', selection).state, 'requesting');
  document.emit('fullscreenchange');
  assert.deepEqual(call('video.fullscreen.status', selection), {
    state: 'entered', entered: true, exited: false, playback: null,
  });

  video.pause();
  video.playbackRate = 0.5;
  await document.exitFullscreen();
  assert.deepEqual(call('video.fullscreen.status', selection), {
    state: 'exited', entered: true, exited: true, playback: 'restored',
  });
  assert.equal(video.paused, false);
  assert.equal(video.plays, 1);
  assert.equal(video.playbackRate, 1.25);
  assert.equal(control.plays, 0);
  assert.equal(control.requests, 0);
});

test('expiry, replacement and revocation remove gesture controls', t => {
  const { api, bind, call, replace, video, buttons, observers } = fixture(t);
  let selection = bind();
  call('video.fullscreen.arm', selection);
  const [expired] = buttons;
  t.mock.timers.tick(15_000);
  assert.equal(call('video.fullscreen.status', selection).state, 'expired');
  expired.emit('click');

  call('video.fullscreen.arm', selection);
  const [previous] = buttons;
  const replacement = replace();
  previous.emit('click');
  assert.equal(video.requests, 0);
  assert.equal(replacement.requests, 0);
  assert.equal(buttons.size, 0);

  selection = bind();
  call('video.fullscreen.arm', selection);
  api.close();
  assert.equal(buttons.size, 0);
  assert.equal(observers.size, 0);
  assert.equal(replacement.frameCallback, null);
  assert.throws(() => call('video.observe', selection), { code: 'stale' });
});

test('late fullscreen entry after revocation is exited and cannot reach another selection', async t => {
  const { api, bind, call, document, navigator, video, buttons } = fixture(t);
  const selection = bind();
  call('video.fullscreen.arm', selection);
  const [button] = buttons;
  button.emit('click');
  api.close();

  const second = createSelectedVideoOperations({ document, navigator });
  t.after(() => second.close());
  const other = second.methods['video.bind']({ elementId: 'control' });
  assert.throws(() => second.methods['video.fullscreen.arm'](other), { code: 'busy' });
  document.fullscreenElement = video;
  video.completeRequest();
  await Promise.resolve();
  assert.equal(document.fullscreenElement, null);
  assert.equal(second.methods['video.fullscreen.arm'](other).state, 'armed');
});
