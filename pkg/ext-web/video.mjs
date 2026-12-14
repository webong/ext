import { PeerError } from './index.mjs';

const VIDEO_LIFETIME_MS = 120_000;
const OBSERVATION_INTERVAL_MS = 250;
const STALL_TIMEOUT_MS = 3_000;
const GESTURE_TIMEOUT_MS = 15_000;
const FULLSCREEN_TIMEOUT_MS = 5_000;
const fullscreenControls = new WeakMap();

function finite(value) {
  return Number.isFinite(value) ? value : null;
}

function videoToken() {
  return Array.from(crypto.getRandomValues(new Uint8Array(16)), byte => byte.toString(16).padStart(2, '0')).join('');
}

function fullscreenStatus(state = 'idle') {
  return { state, entered: false, exited: false, playback: null };
}

function inputField(input, field) {
  const value = input?.[field];
  if (typeof value !== 'string' || !value || value.length > 256) {
    throw new PeerError('invalid', `Invalid ${field}`);
  }
  return value;
}

/** A single selected-document grant owns one original video element at a time. */
export function createSelectedVideoOperations({ document = globalThis.document, navigator = globalThis.navigator } = {}) {
  const view = document?.defaultView;
  const supported = Boolean(view?.HTMLVideoElement && view?.MutationObserver);
  let selection;
  let closed = false;
  let lastObservation = -Infinity;

  function exact(record) {
    const { element, elementId } = record;
    return element.isConnected && element.ownerDocument === document && document.getElementById(elementId) === element;
  }

  function current(record) {
    return !closed && record === selection && exact(record) && Date.now() < record.expiresAt && !record.element.ended;
  }

  function permitsFullscreen(element) {
    const prototype = view?.HTMLVideoElement?.prototype;
    return document?.fullscreenEnabled === true && typeof document.exitFullscreen === 'function'
      && typeof (element ?? prototype)?.requestFullscreen === 'function';
  }

  const fullscreen = supported && permitsFullscreen();

  function dropControl(record) {
    const control = record.control;
    if (!control) return;
    clearTimeout(control.timer);
    control.button.removeEventListener('click', control.use);
    control.button.remove();
    document.removeEventListener('fullscreenchange', control.change);
    record.control = undefined;
    if (!control.pending) fullscreenControls.delete(document);
  }

  function exitOwnedFullscreen(record) {
    if (document.fullscreenElement !== record.element) return;
    try { void document.exitFullscreen().catch(() => {}); } catch {}
  }

  function dispose(record) {
    selection = undefined;
    clearTimeout(record.timer);
    clearTimeout(record.stallTimer);
    record.observer.disconnect();
    for (const [event, listener] of record.listeners) record.element.removeEventListener(event, listener);
    if (record.frameRequest !== undefined) record.element.cancelVideoFrameCallback(record.frameRequest);
    if (record.control && ['requesting', 'entered'].includes(record.status.state)) exitOwnedFullscreen(record);
    dropControl(record);
  }

  function requireVideo(input) {
    const video = inputField(input, 'video');
    if (selection?.video !== video) throw new PeerError('stale', 'Video handle is stale');
    if (current(selection)) return selection;
    dispose(selection);
    throw new PeerError('stale', 'Video handle is stale');
  }

  function queueFrame(record) {
    if (!record.frameTiming || record.frameRequest !== undefined) return;
    try {
      record.frameRequest = record.element.requestVideoFrameCallback((_, metadata) => {
        record.frameRequest = undefined;
        if (!current(record)) return;
        const mediaTime = finite(metadata.mediaTime);
        const presentedFrames = metadata.presentedFrames;
        if (mediaTime !== null && Number.isSafeInteger(presentedFrames) && presentedFrames >= 0) {
          record.frame = { mediaTime, presentedFrames };
        }
      });
    } catch {
      record.frameTiming = false;
      record.frame = undefined;
    }
  }

  function bind(input) {
    const elementId = inputField(input, 'elementId');
    if (selection) {
      if (current(selection)) throw new PeerError('busy', 'Release the current video before binding another');
      dispose(selection);
    }
    const element = document.getElementById(elementId);
    if (!(element instanceof view.HTMLVideoElement) || !element.isConnected || element.ended) {
      throw new PeerError('unavailable', 'The selected element is not a live video');
    }
    const record = {
      element, elementId, video: videoToken(), expiresAt: Date.now() + VIDEO_LIFETIME_MS,
      status: fullscreenStatus(),
      frameTiming: typeof element.requestVideoFrameCallback === 'function' && typeof element.cancelVideoFrameCallback === 'function',
      listeners: [],
    };
    selection = record;
    const release = () => { if (record === selection) dispose(record); };
    const stopWaiting = event => {
      if (!event.isTrusted) return;
      clearTimeout(record.stallTimer);
      record.stallTimer = undefined;
    };
    const startWaiting = event => {
      if (event.isTrusted && !element.paused && record.stallTimer === undefined) {
        record.stallTimer = setTimeout(release, STALL_TIMEOUT_MS);
      }
    };
    const mediaStopped = event => { if (event.isTrusted) release(); };
    record.listeners = [
      ['ended', mediaStopped], ['stalled', mediaStopped], ['emptied', mediaStopped], ['error', mediaStopped],
      ['waiting', startWaiting], ['playing', stopWaiting], ['pause', stopWaiting],
    ];
    for (const [event, listener] of record.listeners) element.addEventListener(event, listener);
    record.observer = new view.MutationObserver(records => {
      // A remove-and-reinsert in the same task ends this handle as well.
      if (!exact(record) || records.some(change => Array.from(change.removedNodes).some(node => node.contains(element)))) release();
    });
    record.observer.observe(document, { childList: true, subtree: true, attributes: true, attributeFilter: ['id'] });
    record.timer = setTimeout(release, VIDEO_LIFETIME_MS);
    queueFrame(record);
    return {
      video: record.video, expiresAt: record.expiresAt, fullscreen: fullscreen && permitsFullscreen(element),
      observations: record.frameTiming ? ['playback', 'frame-timing'] : ['playback'],
    };
  }

  function observe(input) {
    const record = requireVideo(input);
    const now = Date.now();
    if (now - lastObservation < OBSERVATION_INTERVAL_MS) throw new PeerError('busy', 'Try again after 250 ms');
    lastObservation = now;
    queueFrame(record);
    const { element } = record;
    const observation = {
      currentTime: finite(element.currentTime), duration: finite(element.duration),
      width: element.videoWidth, height: element.videoHeight, paused: element.paused,
      playbackRate: finite(element.playbackRate), readyState: element.readyState,
    };
    if (record.frameTiming) observation.frame = record.frame ?? null;
    return observation;
  }

  function restorePlayback(record, before) {
    record.status.playback = 'pending';
    const { element } = record;
    try {
      if (before.rate !== element.playbackRate) element.playbackRate = before.rate;
      if (before.paused && !element.paused) element.pause();
      if (!before.paused && element.paused) {
        const status = record.status;
        Promise.resolve(element.play()).then(
          () => { status.playback = 'restored'; },
          () => { status.playback = 'failed'; },
        );
        return;
      }
      record.status.playback = 'restored';
    } catch {
      record.status.playback = 'failed';
    }
  }

  function arm(input) {
    const record = requireVideo(input);
    const { element } = record;
    if (!permitsFullscreen(element)) throw new PeerError('unsupported', 'Fullscreen is unavailable in this document');
    if (!document.body) throw new PeerError('unavailable', 'The selected document is still loading');
    if (document.fullscreenElement || fullscreenControls.has(document)) throw new PeerError('busy', 'Fullscreen is already active or armed');
    record.status = fullscreenStatus('armed');

    const button = document.createElement('button');
    button.type = 'button';
    button.textContent = 'Enter video fullscreen';
    button.style.cssText = 'position:fixed;bottom:1rem;right:1rem;z-index:2147483647;padding:.6rem 1rem';
    const control = { button };
    const active = () => record.control === control;
    const fail = state => {
      if (!active()) return;
      if (record.status.state === 'requesting') exitOwnedFullscreen(record);
      record.status.state = state;
      dropControl(record);
    };
    const settled = failed => {
      control.pending = false;
      if (active()) {
        if (failed) fail('failed');
      } else {
        fullscreenControls.delete(document);
        if (!failed) exitOwnedFullscreen(record);
      }
    };
    control.change = event => {
      if (!active() || !event.isTrusted) return;
      if (!current(record)) {
        dispose(record);
        return;
      }
      if (record.status.state === 'requesting' && document.fullscreenElement === element) {
        clearTimeout(control.timer);
        record.status.state = 'entered';
        record.status.entered = true;
      } else if (record.status.state === 'entered' && document.fullscreenElement !== element) {
        record.status.state = 'exited';
        record.status.exited = true;
        restorePlayback(record, control.before);
        dropControl(record);
      }
    };
    control.use = event => {
      if (!active() || record.status.state !== 'armed' || !event.isTrusted || navigator?.userActivation?.isActive === false) return;
      if (!current(record)) {
        dispose(record);
        return;
      }
      if (!permitsFullscreen(element) || document.fullscreenElement) {
        fail('failed');
        return;
      }
      event.preventDefault();
      event.stopPropagation();
      clearTimeout(control.timer);
      button.remove();
      control.before = { paused: element.paused, rate: element.playbackRate };
      record.status.state = 'requesting';
      control.pending = true;
      try {
        // The native call runs on the real click stack before any asynchronous work.
        Promise.resolve(element.requestFullscreen()).then(() => settled(false), () => settled(true));
        control.timer = setTimeout(() => fail('failed'), FULLSCREEN_TIMEOUT_MS);
      } catch {
        settled(true);
      }
    };
    record.control = control;
    fullscreenControls.set(document, control);
    document.addEventListener('fullscreenchange', control.change);
    button.addEventListener('click', control.use);
    document.body.append(button);
    control.timer = setTimeout(() => fail('expired'), GESTURE_TIMEOUT_MS);
    return { ...record.status };
  }

  const handlers = supported ? {
    'video.bind': bind,
    'video.observe': observe,
    ...(fullscreen && {
      'video.fullscreen.arm': arm,
      'video.fullscreen.status': input => ({ ...requireVideo(input).status }),
    }),
    'video.release': input => { dispose(requireVideo(input)); return {}; },
  } : {};
  const methods = Object.fromEntries(Object.entries(handlers).map(([name, dispatch]) => [name, (input, { signal } = {}) => {
    if (closed) throw new PeerError('stale', 'Video access ended');
    if (signal?.aborted) throw new PeerError('cancelled', 'Call cancelled');
    return dispatch(input);
  }]));
  return {
    capabilities: Object.keys(methods),
    methods,
    close() {
      if (closed) return;
      closed = true;
      if (selection) dispose(selection);
    },
  };
}
