import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createVideoMotion } from './motion.mjs';

function setup(t, { srcObject, unreadable } = {}) {
  t.mock.timers.enable({ apis: ['setInterval'] });
  let now = 0;
  t.mock.method(performance, 'now', () => now);
  const view = new EventTarget();
  view.MutationObserver = class { constructor(run) { view.mutate = run; } observe() {} disconnect() {} };
  let shade = 0;
  const document = { defaultView: view, createElement: () => ({ getContext: () => ({
    drawImage() {},
    getImageData(x, y, width, height) {
      if (unreadable) throw new Error('tainted');
      return { data: new Uint8ClampedArray(width * height * 4).fill(shade) };
    },
  }) }) };
  const video = Object.assign(new EventTarget(), {
    ownerDocument: document, isConnected: true, playbackRate: 1, srcObject,
    requestVideoFrameCallback(run) { video.frame = run; return 1; },
    cancelVideoFrameCallback() { video.frame = undefined; },
  });
  const log = [];
  const motion = createVideoMotion(video, {
    onSample: ({ mediaTime, movement }) => log.push([mediaTime, movement]),
    onReset: () => log.push('reset'), onEnd: error => log.push(error?.code ?? 'end'),
  });
  return { motion, video, view, log, show(mediaTime, value) { shade = value; video.frame(0, { mediaTime }); },
    pass(ms) { now += ms; t.mock.timers.tick(ms); } };
}

test('movement is the average change over at least 75 ms of video', t => {
  const { motion, log, show } = setup(t);
  motion.start();
  show(0, 0);
  show(0.1, 255);
  show(0.12, 255); // too soon, so it counts toward the next sample
  show(0.2, 0);
  assert.deepEqual(log, [[0.1, 1], [0.2, 0.5]]);
});

test('a pause or a seek starts again, and the end is said once', t => {
  const { motion, video, log, show } = setup(t);
  motion.start();
  show(0, 0);
  video.dispatchEvent(new Event('seeking'));
  show(5, 255);
  assert.deepEqual(log, ['reset'], 'nothing is compared across a seek');
  video.dispatchEvent(new Event('ended'));
  motion.stop();
  video.dispatchEvent(new Event('pause'));
  assert.deepEqual(log, ['reset', 'end']);
  assert.equal(video.frame, undefined);
  assert.throws(() => motion.start(), { code: 'stale' });
});

test('removal, page exit and an unreadable video end it', t => {
  const removed = setup(t);
  removed.motion.start();
  removed.video.isConnected = false;
  removed.view.mutate();
  assert.deepEqual(removed.log, ['end']);
  t.mock.timers.reset();
  const left = setup(t);
  left.motion.start();
  left.view.dispatchEvent(new Event('pagehide'));
  assert.deepEqual(left.log, ['end']);
  t.mock.timers.reset();
  const tainted = setup(t, { unreadable: true });
  tainted.motion.start();
  tainted.show(0, 0);
  assert.deepEqual(tainted.log, ['denied']);
});

test('a live video resets in a gap and ends with its tracks', t => {
  const tracks = [{ readyState: 'live' }];
  const { motion, log, show, pass } = setup(t, { srcObject: { getVideoTracks: () => tracks } });
  motion.start();
  show(0, 0);
  pass(150);
  assert.deepEqual(log, []);
  pass(50);
  pass(200);
  assert.deepEqual(log, ['reset'], 'one gap, one reset');
  tracks[0].readyState = 'ended';
  pass(50);
  assert.deepEqual(log, ['reset', 'end']);
});
