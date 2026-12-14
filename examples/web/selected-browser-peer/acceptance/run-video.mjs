import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { until } from './browser.mjs';
import { runSuite } from './run.mjs';

const operations = ['video.bind', 'video.observe', 'video.fullscreen.arm', 'video.fullscreen.status', 'video.release'];
const html = '<video id="sample" muted autoplay loop playsinline src="/media.webm"></video>';

async function prepare(directory) {
  const path = join(directory, 'media.webm');
  await promisify(execFile)(process.env.EXT_FFMPEG ?? 'ffmpeg', [
    '-hide_banner', '-loglevel', 'error', '-f', 'lavfi', '-i', 'testsrc2=size=96x64:rate=15:duration=8',
    '-c:v', 'libvpx-vp9', '-pix_fmt', 'yuv420p', path,
  ]);
  return path;
}

async function check({ target, control, handle, methods, call }) {
  for (const operation of operations) assert.ok(methods.includes(operation), `missing ${operation}; offered ${methods}`);
  const controlBefore = await control.evaluate('({ paused: document.getElementById("sample").paused, rate: document.getElementById("sample").playbackRate })');
  await target.activate();
  await until(() => target.evaluate('document.getElementById("sample").currentTime > 0'), 'playing selected video');
  const binding = (await call('video.bind', { handle, elementId: 'sample' })).value;
  assert.ok(binding?.video, JSON.stringify(binding));
  assert.equal(binding.fullscreen, true);
  assert.ok(binding.observations.includes('playback'));
  const input = { handle, video: binding.video };
  const observation = (await call('video.observe', input)).value;
  assert.equal(observation?.paused, false);
  assert.equal(observation.width, 96);
  assert.equal(observation.height, 64);
  if (binding.observations.includes('frame-timing')) {
    await until(async () => (await call('video.observe', input)).value?.frame?.presentedFrames > 0, 'supported frame timings');
  }
  assert.equal((await call('video.fullscreen.arm', input)).value?.state, 'armed');
  await target.evaluate('[...document.querySelectorAll("button")].find(button => button.textContent === "Enter video fullscreen").click()');
  assert.equal((await call('video.fullscreen.status', input)).value?.state, 'armed');
  assert.equal(await target.evaluate('document.fullscreenElement === null'), true);
  const point = await target.evaluate(`(() => {
    const button = [...document.querySelectorAll('button')].find(button => button.textContent === 'Enter video fullscreen');
    const rect = button.getBoundingClientRect();
    return { x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 };
  })()`);
  await target.click(point.x, point.y);
  await until(async () => {
    const result = await call('video.fullscreen.status', input);
    if (result.value?.state === 'failed') throw new Error(JSON.stringify(result));
    return result.value?.entered;
  }, 'trusted fullscreen entry');
  assert.equal(await target.evaluate('document.fullscreenElement === document.getElementById("sample")'), true);
  assert.equal(await control.evaluate('document.fullscreenElement === null && !document.querySelector("button")'), true);

  // Change playback during the fullscreen session to demonstrate restoration.
  await target.evaluate(`(() => { const video = document.getElementById('sample'); video.pause(); video.playbackRate = 1.5; })()`);
  assert.equal(await target.evaluate('document.getElementById("sample").paused'), true);
  await target.evaluate('document.exitFullscreen()');
  await until(async () => {
    const result = await call('video.fullscreen.status', input);
    return result.value?.exited && result.value.playback === 'restored';
  }, 'fullscreen exit and playback restoration');
  assert.deepEqual(await target.evaluate('({ paused: document.getElementById("sample").paused, rate: document.getElementById("sample").playbackRate })'),
    { paused: false, rate: 1 });
  assert.deepEqual(await control.evaluate('({ paused: document.getElementById("sample").paused, rate: document.getElementById("sample").playbackRate })'),
    controlBefore);

  await target.evaluate(`(() => { const video = document.getElementById('sample'); video.replaceWith(video.cloneNode(true)); })()`);
  assert.equal((await call('video.observe', input)).error?.code, 'stale');
  const replacement = (await call('video.bind', { handle, elementId: 'sample' })).value;
  assert.ok(replacement?.video && replacement.video !== binding.video);
  return { handle, video: replacement.video };
}

await runSuite({ video: { operations, html, prepare, check } });
