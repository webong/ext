import { PeerError } from './index.mjs';

const WIDTH = 32, HEIGHT = 24;
const SAMPLE_SECONDS = 0.075; // of the video's own time
const LIVE_GAP_MS = 200;

/**
 * Measures how much a video's picture changes, from 0 to 1. Camera movement and cuts count too. Frames stay
 * in a small canvas in the document, and only the numbers leave it.
 */
export function createVideoMotion(video, { onSample, onReset, onEnd } = {}) {
  if (typeof onSample !== 'function') throw new PeerError('invalid', 'A sample listener is required');
  const document = video?.ownerDocument;
  const view = document?.defaultView;
  const canvas = document?.createElement('canvas');
  const pixels = canvas?.getContext('2d', { willReadFrequently: true });
  if (!view || !pixels || typeof video.requestVideoFrameCallback !== 'function') throw new PeerError('unsupported', 'Video frames are unavailable');
  Object.assign(canvas, { width: WIDTH, height: HEIGHT });

  const stream = typeof video.srcObject?.getVideoTracks === 'function' ? video.srcObject : undefined;
  const liveTracks = () => stream.getVideoTracks().filter(track => track.readyState === 'live');
  const tracks = stream ? liveTracks() : [];
  let state = 'idle';
  let request, timer, previous, lastFrameAt;
  let lastTime = -Infinity, total = 0, frames = 0;

  function forget() {
    previous = lastFrameAt = undefined;
    lastTime = -Infinity;
    total = frames = 0;
  }
  // What came before a pause, a seek or a gap says nothing about what comes after it.
  const reset = () => { forget(); onReset?.(); };
  const end = () => stop();

  function original() {
    if (!video.isConnected || video.ownerDocument !== document) return false;
    if (!stream) return true;
    const now = liveTracks();
    return video.srcObject === stream && now.length > 0 && now.length === tracks.length && tracks.every(track => now.includes(track));
  }

  function check() {
    if (state !== 'running') return false;
    if (!original()) { stop(); return false; }
    if (lastFrameAt !== undefined && performance.now() - lastFrameAt >= LIVE_GAP_MS) reset();
    return state === 'running';
  }

  function frame(_, { mediaTime }) {
    if (!check()) return;
    request = video.requestVideoFrameCallback(frame);
    if (video.paused || video.seeking || video.ended) return;
    if (stream) lastFrameAt = performance.now();
    let current;
    try {
      pixels.drawImage(video, 0, 0, WIDTH, HEIGHT);
      current = pixels.getImageData(0, 0, WIDTH, HEIGHT).data;
    } catch (cause) {
      stop(new PeerError('denied', 'The document may not read this video', { cause }));
      return;
    }
    const before = previous;
    previous = current;
    if (!before) return;
    let change = 0;
    for (let i = 0; i < current.length; i += 4) {
      change += Math.abs(current[i] - before[i]) + Math.abs(current[i + 1] - before[i + 1]) + Math.abs(current[i + 2] - before[i + 2]);
    }
    total += change / (WIDTH * HEIGHT * 3 * 255);
    frames++;
    if (mediaTime - lastTime < SAMPLE_SECONDS * Math.abs(video.playbackRate)) return;
    const movement = total / frames;
    lastTime = mediaTime;
    total = frames = 0;
    onSample({ mediaTime, movement });
  }

  const listeners = [
    ...['pause', 'seeking', 'ratechange', 'waiting'].map(name => [video, name, reset]),
    ...['emptied', 'abort', 'error', 'ended'].map(name => [video, name, end]),
    [view, 'pagehide', end],
  ];
  const removal = new view.MutationObserver(() => { if (!original()) stop(); });

  function stop(error) {
    if (state !== 'running') { state = 'ended'; return; }
    state = 'ended';
    video.cancelVideoFrameCallback?.(request);
    clearInterval(timer);
    for (const [target, name, listener] of listeners) target.removeEventListener(name, listener);
    removal.disconnect();
    forget();
    onEnd?.(error);
  }

  return {
    start() {
      if (state !== 'idle') throw new PeerError('stale', 'Measure a video once');
      if (!original()) throw new PeerError('stale', 'The video or its live tracks are gone');
      state = 'running';
      for (const [target, name, listener] of listeners) target.addEventListener(name, listener);
      removal.observe(document, { subtree: true, childList: true });
      // A live source can stop, or a script can end its track, without an event.
      if (stream) timer = setInterval(check, 50);
      request = video.requestVideoFrameCallback(frame);
    },
    stop: () => stop(),
  };
}
